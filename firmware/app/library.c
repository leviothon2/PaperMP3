/**
 * @file    library.c
 * @brief   Background-built music library index (see library.h).
 */
#include "library.h"
#include "playlist.h"
#include "settings.h"
#include "diag.h"
#include "../audio/tags.h"
#include "../audio/decoder.h"
#include "../audio/dsd.h"
#include "artcache.h"
#include "textx.h"
#include "organise.h"
#include "powerlab.h"
#include "ff.h"
#include "stm32u5xx_hal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define LIB_DIR    "0:/.eplayer"
#define F_TRACKS   LIB_DIR "/tracks.db"
#define F_ARTISTS  LIB_DIR "/artists.db"
#define F_ALBUMS   LIB_DIR "/albums.db"
#define F_ALBAZ    LIB_DIR "/albaz.db"
#define F_SONGAZ   LIB_DIR "/songaz.db"
#define F_PATHS    LIB_DIR "/paths.db"
#define F_TMP      LIB_DIR "/build.tmp"
/* 3.0.0 library check                                                    */
#define F_PROBLEMS LIB_DIR "/problems.txt"    /* reason<TAB>path, for a PC  */
#define F_REPORT   LIB_DIR "/report.bin"      /* counts + "OK pressed"      */
#define F_PLAYALL  LIB_DIR "/playall.idx"     /* Play all: songs that pass  */
#define F_PLAYTMP  LIB_DIR "/playall.tmp"
#define REPORT_MAGIC 0x50524C45u              /* "ELRP"                      */
#define F_ARTDONE  ARTCACHE_DIR "/done"     /* index sig the art pass completed */
#define ART_TRIES  4u                       /* tracks tried per album       */
#define F_ARTSKIP  ARTCACHE_DIR "/skip"     /* 2.9.1: keys that crashed     */
#define SKIP_MAX   32u

#define LIB_MAX_TRACKS   4096u
#define LIB_MAX_ARTISTS  1024u
#define LIB_MAX_ALBUMS   1536u
#define KEY_LEN          16           /* sort key prefix kept in RAM       */
#define TKEY_LEN         22           /* title sort key                    */
#define LIB_MAGIC        0x42494C45u  /* "ELIB"                            */
#define LIB_VERSION      4u           /* 3.0.0: library check (forces a rebuild) */
/* Per main-loop lap. 2.9.1: builds run only in the "Updating library"
 * screen with playback parked, so they may take longer laps.             */
#define SLICE_MS         (s_excl ? 40u : 12u)

typedef struct {
    uint32_t magic, version, count, n_artists, n_albums, sig, truncated, rsv;
} lib_hdr_t;                                           /* 32 bytes        */

typedef struct {                                       /* build.tmp       */
    char     path[256];
    char     title[LIB_NAME_MAX];
    char     artist[LIB_NAME_MAX];
    char     album[LIB_NAME_MAX];
    uint16_t trackno;
    uint8_t  disc;
    uint8_t  pad;
} tmp_rec_t;

typedef struct { uint32_t hash; uint16_t idx; uint16_t pad; } path_ent_t;

/* ---- build arena (only used while building) ------------------------------ */

typedef struct { char key[KEY_LEN]; uint32_t hash; } art_e_t;            /* 20 */
typedef struct { char key[KEY_LEN]; uint32_t hash; uint16_t artist, pad; } alb_e_t; /* 24 */
typedef struct { uint16_t artist, album, dt, rec; } trk_e_t;             /* 8  */
typedef struct { char key[TKEY_LEN]; uint16_t idx; } song_e_t;           /* 24 */

#define HT_ART  2048u
#define HT_ALB  4096u
typedef struct {
    art_e_t  art[LIB_MAX_ARTISTS];
    alb_e_t  alb[LIB_MAX_ALBUMS];
    trk_e_t  trk[LIB_MAX_TRACKS];
    uint16_t art_order[LIB_MAX_ARTISTS];
    uint16_t alb_order[LIB_MAX_ALBUMS];
    union {                                   /* hash tables, then ranks  */
        struct { uint16_t art_ht[HT_ART]; uint16_t alb_ht[HT_ALB]; } h;
        struct { uint16_t art_rank[LIB_MAX_ARTISTS]; uint16_t alb_rank[LIB_MAX_ALBUMS]; } r;
    } u;
} arena_a_t;

typedef union {
    arena_a_t  a;
    song_e_t   songs[LIB_MAX_TRACKS];
    path_ent_t paths[LIB_MAX_TRACKS];
} arena_t;

static arena_t s_ar;

/* ---- state ------------------------------------------------------------------- */

typedef enum {
    S_NONE, S_CHECK,
    S_ORGANISE,                           /* 3.0.0: sort loose /Music files */
    S_TAGS, S_SORT, S_WRITE, S_ALBAZ, S_SONGS_READ,
    S_SONGS_WRITE, S_PATHS_READ, S_PATHS_WRITE,
    S_GLYPHS,                             /* 3.0.0: non-ASCII glyph file    */
    S_FINISH,
    S_ART,                                /* 2.9.0: index READY, covers   */
} step_t;

static lib_state_t s_state = LIB_IDLE;
static step_t      s_step;
static lib_hdr_t   s_hdr;                 /* of the READY index            */
static uint32_t    s_mount_seq;           /* mount the index was checked on*/
static uint32_t    s_build_seq;
static bool        s_force;

/* 2.9.0 art pass + arena lending */
static bool     s_art_force, s_art_check, s_art_job;
static uint32_t s_art_alb, s_art_trk, s_art_tries;
static uint32_t s_art_last_key;
static bool     s_lent;
static bool     s_excl;                   /* 2.9.1: update screen is up    */
static uint32_t s_skip[SKIP_MAX], s_nskip, s_art_skipped, s_seen_mount;
static void   (*s_reclaim)(void);

/* 3.0.0 library check */
static lib_report_t s_rep;                /* of the READY index            */
static bool         s_rep_loaded;
static uint32_t     s_rep_none_seq = 0xFFFFFFFFu;   /* mount with no report */
static FIL          s_prob, s_pall;
static bool         s_glyph_started;
static bool         s_org_ran;            /* this request already sorted   */
static bool         s_prob_open, s_pall_open;

static const char *const k_reason[LIB_R_N] = {
    "Apple Lossless", "Copy-protected", "Fragmented M4A", "Over 2 channels",
    "Unsupported codec", "DSD256", "Too big for memory", "Damaged file",
};

const char *library_reason_text(unsigned r) { return r < LIB_R_N ? k_reason[r] : "?"; }

/* build bookkeeping */
static uint32_t s_total_lines, s_scan_sig, s_lines_done;
static uint32_t s_ntrk, s_nart, s_nalb, s_pos;
static bool     s_trunc;
static FIL      s_scan, s_tmp, s_ftr, s_far, s_fal;
static bool     s_scan_open, s_tmp_open, s_ftr_open, s_far_open, s_fal_open;
/* streaming writer state (S_WRITE) */
static lib_artist_t s_cur_art;
static lib_album_t  s_cur_alb;
static int32_t      s_cur_art_rank, s_cur_alb_rank;
static uint32_t     s_alb_written, s_art_written;

/* readers (READY) */
typedef enum { RF_TRACKS, RF_ARTISTS, RF_ALBUMS, RF_ALBAZ, RF_SONGAZ, RF_PATHS, RF_N } rf_t;
static const char *const k_rf_path[RF_N] = { F_TRACKS, F_ARTISTS, F_ALBUMS, F_ALBAZ, F_SONGAZ, F_PATHS };
static FIL  s_rf[RF_N];
static bool s_rf_open[RF_N];

/* ---- helpers ------------------------------------------------------------------- */

/* Case-insensitive FNV-1a. Paths are normalised on the way: a leading
 * "0:" is dropped and '\\' counts as '/', so "0:/Music/a.mp3",
 * "/Music/a.mp3" and "\\Music\\a.mp3" (Windows playlists) all match.       */
static uint32_t fnv_up(const char *s)
{
    uint32_t h = 2166136261u;
    if (s[0] == '0' && s[1] == ':') s += 2;
    for (; *s; s++) {
        uint8_t c = (uint8_t)*s;
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c == '\\') c = '/';
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

static bool path_eq(const char *a, const char *b)
{
    if (a[0] == '0' && a[1] == ':') a += 2;
    if (b[0] == '0' && b[1] == ':') b += 2;
    for (;; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x == '\\') x = '/';
        if (y == '\\') y = '/';
        if (x != y) return false;
        if (!x) return true;
    }
}

/* Upper-cased sort key; a leading "The " is ignored ("The Beatles" sorts
 * under B).                                                              */
static void make_key(char *key, int len, const char *s)
{
    if (!strncasecmp(s, "the ", 4) && s[4]) s += 4;
    int i = 0;
    for (; i < len && s[i]; i++) {
        char c = s[i];
        key[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    for (; i < len; i++) key[i] = 0;
}

static void copy_name(char *dst, const char *src, const char *fallback)
{
    const char *s = (src && src[0]) ? src : fallback;
    strncpy(dst, s, LIB_NAME_MAX - 1);
    dst[LIB_NAME_MAX - 1] = '\0';
    /* 3.0.0: names are UTF-8 - don't leave half a character at the end. */
    size_t n = strlen(dst), k = n;
    while (k && ((uint8_t)dst[k - 1] & 0xC0) == 0x80) k--;   /* continuation */
    if (k) {
        uint8_t c = (uint8_t)dst[k - 1];
        size_t need = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        if (n - (k - 1) < need) dst[k - 1] = '\0';
    }
}

static bool rd_at(FIL *f, uint32_t off, void *buf, uint32_t n)
{
    UINT br;
    if (f_lseek(f, off) != FR_OK) return false;
    return f_read(f, buf, n, &br) == FR_OK && br == n;
}

static bool wr(FIL *f, const void *buf, uint32_t n)
{
    UINT bw;
    return f_write(f, buf, n, &bw) == FR_OK && bw == n;
}

static void close_build_files(void)
{
    textx_gen_end();
    organise_abort();
    if (s_prob_open) f_close(&s_prob);
    if (s_pall_open) f_close(&s_pall);
    s_prob_open = s_pall_open = false;
    if (s_scan_open) f_close(&s_scan);
    if (s_tmp_open)  f_close(&s_tmp);
    if (s_ftr_open)  f_close(&s_ftr);
    if (s_far_open)  f_close(&s_far);
    if (s_fal_open)  f_close(&s_fal);
    s_scan_open = s_tmp_open = s_ftr_open = s_far_open = s_fal_open = false;
}

static void close_readers(void)
{
    for (int i = 0; i < RF_N; i++)
        if (s_rf_open[i]) { f_close(&s_rf[i]); s_rf_open[i] = false; }
}

static FIL *reader(rf_t r)
{
    if (s_state != LIB_READY) return NULL;
    if (!s_rf_open[r]) {
        if (f_open(&s_rf[r], k_rf_path[r], FA_READ) != FR_OK) return NULL;
        s_rf_open[r] = true;
    }
    return &s_rf[r];
}

/* 2.9.0: the build arena is idle outside builds and the art pass; the
 * panel's grayscale planner borrows it then. Taken back (the borrower is
 * told first) before the arena is written.                               */
static void arena_take(void)
{
    if (s_lent && s_reclaim) s_reclaim();
    s_lent = false;
}

void library_set_arena_reclaim(void (*cb)(void)) { s_reclaim = cb; }

void *library_arena_lend(size_t need)
{
    if (need > sizeof s_ar || s_step != S_NONE || (s_art_check && settings_mounted()))
        return NULL;
    s_lent = true;
    return &s_ar;
}

void library_arena_return(void) { s_lent = false; }

bool library_busy(void) { return s_step != S_NONE; }

/* 2.9.1: everything after the check waits for the update screen.        */
bool library_wants_exclusive(void) { return s_step > S_CHECK && !s_excl; }
void library_exclusive(bool on) { s_excl = on; }

void library_build_info(lib_build_info_t *b)
{
    memset(b, 0, sizeof *b);
    switch (s_step) {
    case S_NONE: case S_CHECK: break;
    case S_ORGANISE: b->phase = LIB_PHASE_SORT; break;
    case S_TAGS: b->phase = LIB_PHASE_SONGS; b->done = s_lines_done; b->total = s_total_lines; break;
    case S_GLYPHS: b->phase = LIB_PHASE_GLYPHS; b->done = 0; b->total = 0; break;
    case S_ART:
        b->phase = LIB_PHASE_ART; b->done = s_art_alb; b->total = s_hdr.n_albums;
        b->skipped = s_art_skipped;
        break;
    default: b->phase = LIB_PHASE_INDEX; b->done = library_progress(); b->total = 100; break;
    }
}

void library_art_recheck(void) { if (s_state == LIB_READY) s_art_check = true; }

/* The index folder is hidden (FAT attribute), so a computer's file browser
 * doesn't show it by default.                                            */
static void lib_mkdir(void)
{
    f_mkdir(LIB_DIR);
    (void)f_chmod(LIB_DIR, AM_HID, AM_HID);
}

static void fail(void)
{
    close_build_files();
    s_step = S_NONE;
    s_state = LIB_FAILED;
}

/* ---- public control ------------------------------------------------------------ */

lib_state_t library_state(void) { return s_state; }
bool        library_ready(void) { return s_state == LIB_READY; }
uint32_t    library_sig(void)   { return s_hdr.sig; }
bool        library_truncated(void) { return s_hdr.truncated != 0; }
uint32_t    library_track_count(void)  { return library_ready() ? s_hdr.count : 0; }
uint32_t    library_artist_count(void) { return library_ready() ? s_hdr.n_artists : 0; }
uint32_t    library_album_count(void)  { return library_ready() ? s_hdr.n_albums : 0; }

uint8_t library_progress(void)
{
    switch (s_step) {
    case S_ART:
        return (uint8_t)(s_hdr.n_albums ? s_art_alb * 100u / s_hdr.n_albums : 0);
    case S_TAGS:
        return (uint8_t)(s_total_lines ? (s_lines_done * 80u) / s_total_lines : 0);
    case S_SORT:        return 80;
    case S_WRITE:       return (uint8_t)(80 + (s_ntrk ? s_pos * 8u / s_ntrk : 0));
    case S_ALBAZ:       return 88;
    case S_SONGS_READ:
    case S_SONGS_WRITE: return 92;
    case S_PATHS_READ:
    case S_PATHS_WRITE: return 96;
    case S_GLYPHS:      return 98;
    case S_FINISH:      return 99;
    default:            return 0;
    }
}

static void art_stop(void)
{
    if (s_art_job) artcache_job_abort();
    s_art_job = false;
}

void library_close(void)
{
    close_readers();
    textx_close();                        /* 3.0.0: glyph file handle      */
    s_rep_loaded = false;                 /* re-read from the next card    */
    s_rep_none_seq = 0xFFFFFFFFu;
    s_excl = false;
    /* 2.9.0: a READY index may be used from the next card without a new
     * library_request() (resume): check its art pass then too.          */
    if (s_state == LIB_READY) s_art_check = true;
    if (s_step == S_ART) {               /* index stays READY; the pass  */
        art_stop();                      /* resumes after the next mount */
        s_step = S_NONE;
        s_art_check = true;
        return;
    }
    if (s_step != S_NONE) {              /* build interrupted (sleep, MSC) */
        close_build_files();
        s_step = S_NONE;
        s_state = LIB_IDLE;
    }
}

void library_request(void)
{
    if (s_step == S_ART && s_force) { art_stop(); s_step = S_NONE; }
    if (s_step != S_NONE) return;                         /* busy          */
    if (s_state == LIB_READY && s_mount_seq == settings_mount_seq() && !s_force)
        return;
    close_readers();
    s_state = LIB_SCANNING;
    s_step = S_CHECK;
    s_org_ran = false;
}

/* Resume of a library list right after boot: trust the index on the card
 * if its header is valid (its signature is still checked against the
 * resume string by the caller). The next library_request() re-validates
 * against a fresh scan, because s_mount_seq stays stale.                 */
bool library_try_cached(void)
{
    if (s_state == LIB_READY) return true;
    if (s_step != S_NONE || !settings_mounted()) return false;
    FIL f;
    lib_hdr_t h;
    if (f_open(&f, F_TRACKS, FA_READ) != FR_OK) return false;
    bool ok = rd_at(&f, 0, &h, sizeof h);
    f_close(&f);
    if (!ok || h.magic != LIB_MAGIC || h.version != LIB_VERSION || !h.count) return false;
    s_hdr = h;
    s_mount_seq = settings_mount_seq() - 1u;  /* revalidate on next request */
    s_state = LIB_READY;
    s_art_check = true;
    return true;
}

void library_rebuild(void)
{
    s_force = true;
    s_art_force = true;                       /* re-decode every cover     */
    library_close();
    s_state = LIB_IDLE;
    library_request();
}

/* ---- build steps ------------------------------------------------------------------ */

static bool scan_sig(void)
{
    FIL f;
    if (f_open(&f, playlist_scan_path(), FA_READ) != FR_OK) return false;
    char line[256];
    uint32_t h = 2166136261u, n = 0;
    while (f_gets(line, sizeof line, &f)) {
        if (!line[0] || line[0] == '\n' || line[0] == '\r') continue;
        for (const char *p = line; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
        n++;
    }
    f_close(&f);
    s_total_lines = n;
    s_scan_sig = h ^ (n * 0x9E3779B9u) ^ LIB_VERSION;
    return true;
}

static void report_begin(void);

static bool step_organise(uint32_t t0)
{
    uint32_t used = HAL_GetTick() - t0;
    if (organise_step(SLICE_MS > used ? SLICE_MS - used : 1u) != 0) {
        playlist_invalidate_scan();       /* the paths changed             */
        s_force = true;
        s_step = S_CHECK;
    }
    return true;
}

static bool step_check(void)
{
    diag_step(STEP_PLAYLIST_SCAN);
    s_build_seq = settings_mount_seq();
    /* 3.0.0: "Sort Music folder" - loose files in /Music first go into
     * Artist/Album folders (on the update screen), then the scan runs.   */
    if (!s_org_ran && settings_mounted() && settings_get()->auto_organise && organise_needed()) {
        s_org_ran = true;
        lib_mkdir();
        organise_begin();
        s_step = S_ORGANISE;
        return true;
    }
    if (!settings_mounted() || !playlist_ensure_scan() || !scan_sig()) return false;
    if (!s_total_lines) return false;                    /* no music       */

    if (!s_force) {
        FIL f;
        lib_hdr_t h;
        if (f_open(&f, F_TRACKS, FA_READ) == FR_OK) {
            bool ok = rd_at(&f, 0, &h, sizeof h);
            f_close(&f);
            if (ok && h.magic == LIB_MAGIC && h.version == LIB_VERSION &&
                h.sig == s_scan_sig && h.count) {
                s_hdr = h;
                s_mount_seq = s_build_seq;
                s_state = LIB_READY;
                s_step = S_NONE;
                s_art_check = true;
                return true;
            }
        }
    }
    s_force = false;

    /* Full build.                                                         */
    lib_mkdir();
    arena_take();
    memset(&s_ar.a, 0, sizeof s_ar.a);
    for (uint32_t i = 0; i < HT_ART; i++) s_ar.a.u.h.art_ht[i] = 0xFFFF;
    for (uint32_t i = 0; i < HT_ALB; i++) s_ar.a.u.h.alb_ht[i] = 0xFFFF;
    s_ntrk = s_nart = s_nalb = s_lines_done = 0;
    s_trunc = false;
    report_begin();
    (void)textx_gen_begin();              /* 3.0.0: characters in use      */
    if (f_open(&s_scan, playlist_scan_path(), FA_READ) != FR_OK) return false;
    s_scan_open = true;
    if (f_open(&s_tmp, F_TMP, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    s_tmp_open = true;
    s_state = LIB_BUILDING;
    s_step = S_TAGS;
    return true;
}

static int find_or_add_artist(const char *name)
{
    uint32_t h = fnv_up(name);
    uint32_t i = h & (HT_ART - 1);
    for (;;) {
        uint16_t e = s_ar.a.u.h.art_ht[i];
        if (e == 0xFFFF) break;
        if (s_ar.a.art[e].hash == h) return e;
        i = (i + 1) & (HT_ART - 1);
    }
    if (s_nart >= LIB_MAX_ARTISTS) return -1;
    uint16_t id = (uint16_t)s_nart++;
    make_key(s_ar.a.art[id].key, KEY_LEN, name);
    s_ar.a.art[id].hash = h;
    s_ar.a.u.h.art_ht[i] = id;
    return id;
}

static int find_or_add_album(uint16_t artist, const char *name)
{
    uint32_t h = fnv_up(name) ^ ((uint32_t)artist * 0x9E3779B1u);
    uint32_t i = h & (HT_ALB - 1);
    for (;;) {
        uint16_t e = s_ar.a.u.h.alb_ht[i];
        if (e == 0xFFFF) break;
        if (s_ar.a.alb[e].hash == h && s_ar.a.alb[e].artist == artist) return e;
        i = (i + 1) & (HT_ALB - 1);
    }
    if (s_nalb >= LIB_MAX_ALBUMS) return -1;
    uint16_t id = (uint16_t)s_nalb++;
    make_key(s_ar.a.alb[id].key, KEY_LEN, name);
    s_ar.a.alb[id].hash = h;
    s_ar.a.alb[id].artist = artist;
    s_ar.a.u.h.alb_ht[i] = id;
    return id;
}

/* 3.0.0: can this file play? NULL = yes. Opens it the way the player
 * would (for AAC: through the M4A index, and one frame decoded), with
 * playback parked - this only runs on the "Updating library" screen.  */
static const char *probe(const char *path, bool *he)
{
    *he = false;
    if (dec_format_from_path(path) == DEC_FMT_DSD) {
        dsd_info_t di;
        if (!dsd_open(path, &di)) return "Damaged file";
        bool bad = di.rate == DSD_256;
        dsd_close();
        return bad ? "DSD256" : NULL;
    }
    if (!dec_probe(path)) return dec_last_error();
    *he = dec_last_was_he();
    return NULL;
}

static unsigned reason_of(const char *why)
{
    static const struct { const char *t; uint8_t r; } k[] = {
        { "Apple Lossless", LIB_R_ALAC },     { "Encrypted", LIB_R_DRM },
        { "Fragmented", LIB_R_FRAG },         { "Over 2 channels", LIB_R_CHANNELS },
        { "Not AAC", LIB_R_CODEC },           { "Unsupported", LIB_R_CODEC },
        { "No audio track", LIB_R_CODEC },    { "DSD256", LIB_R_DSD256 },
        { "Out of memory", LIB_R_MEMORY },    { "Damaged FLAC", LIB_R_MEMORY },
    };
    for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++)
        if (!strncmp(why, k[i].t, strlen(k[i].t))) return k[i].r;
    return LIB_R_DAMAGED;
}

static void problem(const char *label, const char *path)
{
    if (!s_prob_open) return;
    f_puts(label, &s_prob);
    f_putc('\t', &s_prob);
    f_puts(path, &s_prob);
    f_putc('\n', &s_prob);
}

static void report_begin(void)
{
    memset(&s_rep, 0, sizeof s_rep);
    s_rep.magic = REPORT_MAGIC;
    s_prob_open = f_open(&s_prob, F_PROBLEMS, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK;
    s_pall_open = f_open(&s_pall, F_PLAYTMP, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK;
    if (s_pall_open) {
        char h[24];
        snprintf(h, sizeof h, "#sig %08lx\n", (unsigned long)s_scan_sig);
        f_puts(h, &s_pall);
    }
    /* what the directory scan left out                                   */
    playlist_scan_skips(&s_rep.path_long, &s_rep.path_deep);
    FIL f;
    char line[300];
    if (s_prob_open && f_open(&f, PLAYLIST_SCANSKIP, FA_READ) == FR_OK) {
        while (f_gets(line, sizeof line, &f)) f_puts(line, &s_prob);
        f_close(&f);
    }
    /* and what "Sort Music folder" couldn't move                         */
    if (s_org_ran) {
        organise_counts(&s_rep.organised, &s_rep.organise_failed);
        if (s_prob_open && f_open(&f, ORGANISE_NOTSORTED, FA_READ) == FR_OK) {
            while (f_gets(line, sizeof line, &f)) f_puts(line, &s_prob);
            f_close(&f);
        }
    }
}

static bool step_tags(uint32_t t0)
{
    char path[256];
    static track_tags_t tg;
    static tmp_rec_t rec;
    while (HAL_GetTick() - t0 < SLICE_MS) {
        if (!f_gets(path, sizeof path, &s_scan)) {
            f_close(&s_scan); s_scan_open = false;
            f_close(&s_tmp);  s_tmp_open = false;
            s_step = S_SORT;
            return true;
        }
        char *nl = strpbrk(path, "\r\n");
        if (nl) *nl = '\0';
        if (!path[0]) continue;
        s_lines_done++;
        if (s_ntrk >= LIB_MAX_TRACKS) {           /* 3.0.0: counted, shown */
            s_trunc = true;
            s_rep.over_songs++;
            continue;
        }

        diag_step(STEP_TRACK_TAGS);
        bool he;
        const char *why = probe(path, &he);
        if (why) {                                /* hidden, and reported  */
            unsigned r = reason_of(why);
            s_rep.fail[r]++;
            problem(k_reason[r], path);
            continue;
        }
        if (he) { s_rep.he_aac++; problem("HE-AAC (untested, plays)", path); }

        tags_read(path, &tg, NULL);
        memset(&rec, 0, sizeof rec);
        strncpy(rec.path, path, sizeof rec.path - 1);
        copy_name(rec.title,  tg.title,  "?");
        copy_name(rec.artist, tg.albumartist[0] ? tg.albumartist : tg.artist,
                  "Unknown artist");
        copy_name(rec.album,  tg.album,  "Unknown album");
        textx_gen_add(rec.title);
        textx_gen_add(rec.artist);
        textx_gen_add(rec.album);
        const char *base = strrchr(path, '/');
        textx_gen_add(base ? base + 1 : path);   /* shown when untagged    */
        rec.trackno = tg.track;
        rec.disc    = tg.disc;

        int a = find_or_add_artist(rec.artist);
        int b = (a >= 0) ? find_or_add_album((uint16_t)a, rec.album) : -1;
        if (a < 0 || b < 0) {
            s_trunc = true;
            if (a < 0) s_rep.over_artists++; else s_rep.over_albums++;
            problem(a < 0 ? "Over 1024 artists" : "Over 1536 albums", path);
            continue;
        }
        if (!wr(&s_tmp, &rec, sizeof rec)) return false;
        if (s_pall_open) { f_puts(path, &s_pall); f_putc('\n', &s_pall); }
        trk_e_t *t = &s_ar.a.trk[s_ntrk];
        t->artist = (uint16_t)a;
        t->album  = (uint16_t)b;
        t->dt     = (uint16_t)(((rec.disc & 0x0Fu) << 12) |
                               (rec.trackno > 4095 ? 4095 : rec.trackno));
        t->rec    = (uint16_t)s_ntrk;
        s_ntrk++;
    }
    return true;
}

/* qsort comparators (arena via file statics)                              */
static int cmp_art(const void *x, const void *y)
{
    const art_e_t *a = &s_ar.a.art[*(const uint16_t *)x];
    const art_e_t *b = &s_ar.a.art[*(const uint16_t *)y];
    int c = memcmp(a->key, b->key, KEY_LEN);
    if (c) return c;
    return (a->hash > b->hash) - (a->hash < b->hash);
}
static int cmp_alb(const void *x, const void *y)
{
    const alb_e_t *a = &s_ar.a.alb[*(const uint16_t *)x];
    const alb_e_t *b = &s_ar.a.alb[*(const uint16_t *)y];
    int ra = s_ar.a.u.r.art_rank[a->artist], rb = s_ar.a.u.r.art_rank[b->artist];
    if (ra != rb) return ra - rb;
    int c = memcmp(a->key, b->key, KEY_LEN);
    if (c) return c;
    return (a->hash > b->hash) - (a->hash < b->hash);
}
static int cmp_alb_az(const void *x, const void *y)
{
    const alb_e_t *a = &s_ar.a.alb[*(const uint16_t *)x];
    const alb_e_t *b = &s_ar.a.alb[*(const uint16_t *)y];
    int c = memcmp(a->key, b->key, KEY_LEN);
    if (c) return c;
    int ra = s_ar.a.u.r.art_rank[a->artist], rb = s_ar.a.u.r.art_rank[b->artist];
    return ra - rb;
}
static int cmp_trk(const void *x, const void *y)
{
    const trk_e_t *a = x, *b = y;
    int c = (int)s_ar.a.u.r.art_rank[a->artist] - (int)s_ar.a.u.r.art_rank[b->artist];
    if (c) return c;
    c = (int)s_ar.a.u.r.alb_rank[a->album] - (int)s_ar.a.u.r.alb_rank[b->album];
    if (c) return c;
    c = (int)a->dt - (int)b->dt;
    if (c) return c;
    return (int)a->rec - (int)b->rec;
}
static int cmp_song(const void *x, const void *y)
{
    const song_e_t *a = x, *b = y;
    int c = memcmp(a->key, b->key, TKEY_LEN);
    return c ? c : (int)a->idx - (int)b->idx;
}
static int cmp_path(const void *x, const void *y)
{
    const path_ent_t *a = x, *b = y;
    if (a->hash != b->hash) return (a->hash > b->hash) ? 1 : -1;
    return (int)a->idx - (int)b->idx;
}

static bool step_sort(void)
{
    if (!s_ntrk) return false;
    for (uint32_t i = 0; i < s_nart; i++) s_ar.a.art_order[i] = (uint16_t)i;
    qsort(s_ar.a.art_order, s_nart, sizeof(uint16_t), cmp_art);
    /* hash tables are done with: the union now holds ranks               */
    for (uint32_t i = 0; i < s_nart; i++) s_ar.a.u.r.art_rank[s_ar.a.art_order[i]] = (uint16_t)i;
    for (uint32_t i = 0; i < s_nalb; i++) s_ar.a.alb_order[i] = (uint16_t)i;
    qsort(s_ar.a.alb_order, s_nalb, sizeof(uint16_t), cmp_alb);
    for (uint32_t i = 0; i < s_nalb; i++) s_ar.a.u.r.alb_rank[s_ar.a.alb_order[i]] = (uint16_t)i;
    qsort(s_ar.a.trk, s_ntrk, sizeof(trk_e_t), cmp_trk);

    if (f_open(&s_tmp, F_TMP, FA_READ) != FR_OK) return false;
    s_tmp_open = true;
    if (f_open(&s_ftr, F_TRACKS, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    s_ftr_open = true;
    if (f_open(&s_far, F_ARTISTS, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    s_far_open = true;
    if (f_open(&s_fal, F_ALBUMS, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    s_fal_open = true;
    lib_hdr_t h = { 0 };                       /* magic written at the end */
    if (!wr(&s_ftr, &h, sizeof h)) return false;
    s_pos = 0;
    s_cur_art_rank = s_cur_alb_rank = -1;
    s_alb_written = s_art_written = 0;
    s_step = S_WRITE;
    return true;
}

static bool flush_album(void)
{
    if (s_cur_alb_rank < 0) return true;
    s_alb_written++;
    return wr(&s_fal, &s_cur_alb, sizeof s_cur_alb);
}

static bool flush_artist(void)
{
    if (s_cur_art_rank < 0) return true;
    s_art_written++;
    return wr(&s_far, &s_cur_art, sizeof s_cur_art);
}

static bool step_write(uint32_t t0)
{
    static tmp_rec_t r;
    static lib_track_t t;
    while (s_pos < s_ntrk && HAL_GetTick() - t0 < SLICE_MS) {
        const trk_e_t *e = &s_ar.a.trk[s_pos];
        if (!rd_at(&s_tmp, (uint32_t)e->rec * sizeof r, &r, sizeof r)) return false;
        int ar = s_ar.a.u.r.art_rank[e->artist];
        int al = s_ar.a.u.r.alb_rank[e->album];

        if (al != s_cur_alb_rank) {
            if (!flush_album()) return false;
            if (ar != s_cur_art_rank) {
                if (!flush_artist()) return false;
                memset(&s_cur_art, 0, sizeof s_cur_art);
                copy_name(s_cur_art.name, r.artist, "Unknown artist");
                s_cur_art.first_album = (uint16_t)s_alb_written;
                s_cur_art.first_track = s_pos;
                s_cur_art_rank = ar;
            }
            memset(&s_cur_alb, 0, sizeof s_cur_alb);
            copy_name(s_cur_alb.name, r.album, "Unknown album");
            s_cur_alb.artist = (uint16_t)ar;
            s_cur_alb.first_track = s_pos;
            s_cur_alb_rank = al;
            s_cur_art.n_albums++;
        }
        s_cur_alb.n_tracks++;
        s_cur_art.n_tracks++;

        memset(&t, 0, sizeof t);
        memcpy(t.path, r.path, sizeof t.path);
        memcpy(t.title, r.title, sizeof t.title);
        t.artist  = (uint16_t)ar;
        t.album   = (uint16_t)al;
        t.trackno = r.trackno;
        t.disc    = r.disc;
        if (!wr(&s_ftr, &t, sizeof t)) return false;
        s_pos++;
    }
    if (s_pos >= s_ntrk) {
        if (!flush_album() || !flush_artist()) return false;
        f_close(&s_tmp); s_tmp_open = false;
        f_close(&s_far); s_far_open = false;
        f_close(&s_fal); s_fal_open = false;
        f_close(&s_ftr); s_ftr_open = false;
        s_step = S_ALBAZ;
    }
    return true;
}

static bool step_albaz(void)
{
    /* Albums A-Z: reuse alb_order (album ids), sorted by name.            */
    for (uint32_t i = 0; i < s_nalb; i++) s_ar.a.alb_order[i] = (uint16_t)i;
    qsort(s_ar.a.alb_order, s_nalb, sizeof(uint16_t), cmp_alb_az);
    FIL f;
    if (f_open(&f, F_ALBAZ, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    bool ok = true;
    for (uint32_t i = 0; i < s_nalb && ok; i++) {
        uint16_t rank = s_ar.a.u.r.alb_rank[s_ar.a.alb_order[i]];
        ok = wr(&f, &rank, sizeof rank);
    }
    f_close(&f);
    if (!ok) return false;
    if (f_open(&s_ftr, F_TRACKS, FA_READ) != FR_OK) return false;
    s_ftr_open = true;
    s_pos = 0;
    s_step = S_SONGS_READ;                    /* arena is free from here  */
    return true;
}

static bool step_songs_read(uint32_t t0)
{
    static lib_track_t t;
    while (s_pos < s_ntrk && HAL_GetTick() - t0 < SLICE_MS) {
        if (!rd_at(&s_ftr, sizeof(lib_hdr_t) + s_pos * sizeof t, &t, sizeof t)) return false;
        make_key(s_ar.songs[s_pos].key, TKEY_LEN, t.title);
        s_ar.songs[s_pos].idx = (uint16_t)s_pos;
        s_pos++;
    }
    if (s_pos >= s_ntrk) s_step = S_SONGS_WRITE;
    return true;
}

static bool step_songs_write(void)
{
    qsort(s_ar.songs, s_ntrk, sizeof(song_e_t), cmp_song);
    FIL f;
    if (f_open(&f, F_SONGAZ, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    bool ok = true;
    for (uint32_t i = 0; i < s_ntrk && ok; i++) ok = wr(&f, &s_ar.songs[i].idx, sizeof(uint16_t));
    f_close(&f);
    if (!ok) return false;
    s_pos = 0;
    s_step = S_PATHS_READ;
    return true;
}

static bool step_paths_read(uint32_t t0)
{
    static lib_track_t t;
    while (s_pos < s_ntrk && HAL_GetTick() - t0 < SLICE_MS) {
        if (!rd_at(&s_ftr, sizeof(lib_hdr_t) + s_pos * sizeof t, &t, sizeof t)) return false;
        s_ar.paths[s_pos].hash = fnv_up(t.path);
        s_ar.paths[s_pos].idx  = (uint16_t)s_pos;
        s_ar.paths[s_pos].pad  = 0;
        s_pos++;
    }
    if (s_pos >= s_ntrk) s_step = S_PATHS_WRITE;
    return true;
}

static bool step_paths_write(void)
{
    f_close(&s_ftr); s_ftr_open = false;
    qsort(s_ar.paths, s_ntrk, sizeof(path_ent_t), cmp_path);
    FIL f;
    if (f_open(&f, F_PATHS, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    bool ok = wr(&f, s_ar.paths, s_ntrk * sizeof(path_ent_t));
    f_close(&f);
    if (!ok) return false;
    s_step = S_GLYPHS;
    s_glyph_started = false;
    return true;
}

static bool art_begin(void);
static void check_playlists(void);

/* 3.0.0: the glyph file for every non-ASCII character in use. Playlist
 * and podcast names count too; they are gathered here.                  */
static bool step_glyphs(uint32_t t0)
{
    if (!s_glyph_started) {
        s_glyph_started = true;
        check_playlists();                /* also adds playlist names      */
        DIR d;
        FILINFO fi;
        if (f_opendir(&d, "0:/Podcasts") == FR_OK) {
            while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) textx_gen_add(fi.fname);
            f_closedir(&d);
        }
    }
    uint32_t used = HAL_GetTick() - t0;
    int r = textx_gen_step(SLICE_MS > used ? SLICE_MS - used : 1u);
    if (r != 0) s_step = S_FINISH;        /* failure keeps the old file    */
    return true;
}

/* Playlist limits: more than PL_MAX_LISTS files, names the list screen
 * would cut, lists longer than PL_MAX_TRACKS songs.                      */
static void check_playlists(void)
{
    DIR d;
    FILINFO fi;
    uint32_t n = 0;
    if (f_opendir(&d, "0:/Playlists") != FR_OK) return;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (fi.fattrib & (AM_DIR | AM_HID | AM_SYS) || fi.fname[0] == '.') continue;
        const char *dot = strrchr(fi.fname, '.');
        if (!dot || (strcasecmp(dot, ".m3u") && strcasecmp(dot, ".m3u8") && strcasecmp(dot, ".txt")))
            continue;
        if (++n > PL_MAX_LISTS) { s_rep.lists_over++; problem("Over 32 playlists", fi.fname); continue; }
        if (strlen(fi.fname) >= PL_NAME_MAX) { s_rep.list_name_long++; problem("Playlist name too long", fi.fname); continue; }
        textx_gen_add(fi.fname);
        char p[PL_PATH_MAX + 16], line[PL_PATH_MAX];
        snprintf(p, sizeof p, "0:/Playlists/%s", fi.fname);
        FIL f;
        uint32_t k = 0;
        if (f_open(&f, p, FA_READ) != FR_OK) continue;
        while (f_gets(line, sizeof line, &f))
            if (line[0] && line[0] != '#' && line[0] != '\n' && line[0] != '\r') k++;
        f_close(&f);
        if (k > PL_MAX_TRACKS) { s_rep.list_entries_over++; problem("Playlist over 4096 songs", fi.fname); }
    }
    f_closedir(&d);
}

static uint32_t report_problems(const lib_report_t *r)
{
    uint32_t n = r->path_long + r->path_deep + r->over_songs + r->over_artists +
                 r->over_albums + r->lists_over + r->list_entries_over + r->list_name_long +
                 r->organise_failed;
    for (unsigned i = 0; i < LIB_R_N; i++) n += r->fail[i];
    return n;
}

static void report_finish(const lib_hdr_t *h)
{
    textx_gen_end();
    if (s_prob_open) { f_close(&s_prob); s_prob_open = false; }
    if (s_pall_open) {
        f_close(&s_pall); s_pall_open = false;
        f_unlink(F_PLAYALL);
        f_rename(F_PLAYTMP, F_PLAYALL);
    }
    s_rep.sig = h->sig;
    s_rep.songs = h->count;
    /* The same problems as last time, already seen: don't ask again.    */
    lib_report_t old;
    FIL f;
    UINT br = 0;
    bool same = false;
    if (f_open(&f, F_REPORT, FA_READ) == FR_OK) {
        same = f_read(&f, &old, sizeof old, &br) == FR_OK && br == sizeof old &&
               old.magic == REPORT_MAGIC && old.ack &&
               !memcmp(old.fail, s_rep.fail, sizeof s_rep.fail) &&
               report_problems(&old) == report_problems(&s_rep) &&
               old.he_aac == s_rep.he_aac;
        f_close(&f);
    }
    s_rep.ack = (same || (!report_problems(&s_rep) && !s_rep.he_aac)) ? 1u : 0u;
    if (f_open(&f, F_REPORT, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) {
        UINT bw;
        (void)f_write(&f, &s_rep, sizeof s_rep, &bw);
        f_close(&f);
    }
    s_rep_loaded = true;
}

static bool report_load(void)
{
    if (s_rep_loaded) return s_rep.sig == s_hdr.sig;
    if (s_rep_none_seq == settings_mount_seq()) return false;
    FIL f;
    UINT br = 0;
    if (f_open(&f, F_REPORT, FA_READ) != FR_OK) { s_rep_none_seq = settings_mount_seq(); return false; }
    bool ok = f_read(&f, &s_rep, sizeof s_rep, &br) == FR_OK && br == sizeof s_rep &&
              s_rep.magic == REPORT_MAGIC;
    f_close(&f);
    s_rep_loaded = ok;
    return ok && s_rep.sig == s_hdr.sig;
}

bool library_report(lib_report_t *out)
{
    if (s_state != LIB_READY || !settings_mounted() || !report_load()) return false;
    *out = s_rep;
    return true;
}

bool library_report_pending(void)
{
    if (s_step != S_NONE) return false;
    lib_report_t r;
    return library_report(&r) && !r.ack;
}

void library_report_ack(void)
{
    if (!report_load()) return;
    s_rep.ack = 1;
    FIL f;
    if (f_open(&f, F_REPORT, FA_WRITE | FA_OPEN_EXISTING) == FR_OK) {
        UINT bw;
        (void)f_write(&f, &s_rep, sizeof s_rep, &bw);
        f_close(&f);
    }
}

/* n-th line of problems.txt: "reason<TAB>path".                          */
bool library_problem(uint32_t n, char *why, uint32_t wl, char *path, uint32_t pl)
{
    FIL f;
    char line[300];
    bool found = false;
    if (f_open(&f, F_PROBLEMS, FA_READ) != FR_OK) return false;
    for (uint32_t i = 0; f_gets(line, sizeof line, &f); i++) {
        if (i < n) continue;
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        char *tab = strchr(line, '\t');
        if (!tab) break;
        *tab = '\0';
        snprintf(why, wl, "%s", line);
        snprintf(path, pl, "%s", tab + 1);
        found = true;
        break;
    }
    f_close(&f);
    return found;
}

uint32_t library_problem_count(void)
{
    lib_report_t r;
    if (!library_report(&r)) return 0;
    return report_problems(&r) + r.he_aac;
}

/* Play all = the songs that passed, once this mount's index is checked. */
const char *library_playall_path(void)
{
    if (s_state != LIB_READY || s_mount_seq != settings_mount_seq()) return NULL;
    FIL f;
    char line[24];
    if (f_open(&f, F_PLAYALL, FA_READ) != FR_OK) return NULL;
    bool ok = f_gets(line, sizeof line, &f) &&
              strtoul(line + 5, NULL, 16) == s_hdr.sig && !strncmp(line, "#sig ", 5);
    f_close(&f);
    return ok ? F_PLAYALL : NULL;
}

static bool step_finish(void)
{
    lib_hdr_t h = {
        .magic = LIB_MAGIC, .version = LIB_VERSION, .count = s_ntrk,
        .n_artists = s_art_written, .n_albums = s_alb_written,
        .sig = s_scan_sig, .truncated = s_trunc ? 1u : 0u,
    };
    FIL f;
    if (f_open(&f, F_TRACKS, FA_WRITE | FA_OPEN_EXISTING) != FR_OK) return false;
    bool ok = f_lseek(&f, 0) == FR_OK && wr(&f, &h, sizeof h);
    ok = (f_close(&f) == FR_OK) && ok;
    if (!ok) return false;
    f_unlink(F_TMP);
    report_finish(&h);
    s_hdr = h;
    s_mount_seq = s_build_seq;
    s_state = LIB_READY;
    s_step = S_NONE;
    (void)art_begin();                        /* covers next, same screen  */
    return true;
}

/* ---- 2.9.0: art pass ---------------------------------------------------------------
 * Runs after the index is READY (browsing works meanwhile), one album at a
 * time: the embedded JPEG of one of its first ART_TRIES tracks, else the
 * first track's folder cover, is decoded in SLICE_MS slices into the
 * arena and written to /.eplayer/art/. Albums whose file exists are
 * skipped unless the rebuild was forced. "Unknown album" groups are done
 * per folder. /.eplayer/art/done records the index it finished for.      */

static uint32_t art_done_sig(void)
{
    FIL f;
    uint32_t v = 0;
    if (f_open(&f, F_ARTDONE, FA_READ) == FR_OK) {
        if (!rd_at(&f, 0, &v, sizeof v)) v = 0;
        f_close(&f);
    }
    return v;
}

static bool art_begin(void)
{
    if (!settings_get()->album_art) return false;   /* art off: no pass */
    if (!s_art_force && art_done_sig() == s_hdr.sig) return false;
    /* The index on this card must be the one in s_hdr (card swaps).     */
    FIL f;
    lib_hdr_t h;
    if (f_open(&f, F_TRACKS, FA_READ) != FR_OK) return false;
    bool same = rd_at(&f, 0, &h, sizeof h) && !memcmp(&h, &s_hdr, sizeof h);
    f_close(&f);
    if (!same) return false;
    arena_take();
    f_mkdir(ARTCACHE_DIR);
    artcache_stats_reset();
    /* 2.9.1: covers that crashed or hung a previous pass are skipped.    */
    s_nskip = s_art_skipped = 0;
    if (f_open(&f, F_ARTSKIP, FA_READ) == FR_OK) {
        UINT br = 0;
        (void)f_read(&f, s_skip, sizeof s_skip, &br);
        s_nskip = br / 4u;
        f_close(&f);
    }
    uint32_t bad = artcache_take_crashed();
    if (bad && s_nskip < SKIP_MAX) {
        s_skip[s_nskip++] = bad;
        if (f_open(&f, F_ARTSKIP, FA_WRITE | FA_OPEN_APPEND) == FR_OK) {
            (void)wr(&f, &bad, sizeof bad);
            f_close(&f);
        }
        pl_event(PLE_ART_FAILS, 0xFFFFu);       /* = a cover was quarantined */
    }
    s_art_alb = s_art_trk = s_art_tries = 0;
    s_art_last_key = 0;
    s_art_job = false;
    s_step = S_ART;
    return true;
}

/* Next track to try for the current album; false when the album is done. */
static bool art_next_candidate(lib_album_t *al, uint32_t *key, char *path, bool *folder)
{
    static lib_track_t t;
    static lib_artist_t ar;
    bool unknown = !strcmp(al->name, "Unknown album");
    while (s_art_trk < al->n_tracks) {
        if (!unknown && s_art_tries >= ART_TRIES) return false;
        uint32_t ti = al->first_track + s_art_trk;
        if (!library_track(ti, &t)) return false;
        if (!library_artist(al->artist, &ar)) return false;
        uint32_t k = artcache_key(ar.name, al->name, t.path);
        if (unknown && k == s_art_last_key) { s_art_trk++; continue; }  /* same folder */
        if (unknown) { s_art_last_key = k; s_art_tries = 0; }
        bool skip = false;
        for (uint32_t i = 0; i < s_nskip; i++) if (s_skip[i] == k) skip = true;
        if (skip) s_art_skipped++;
        if (skip || (!s_art_force && artcache_exists(k))) {
            if (!unknown) return false;                 /* album has art */
            s_art_trk++;
            continue;
        }
        *key = k;
        memcpy(path, t.path, sizeof t.path);
        path[sizeof t.path - 1] = '\0';
        s_art_trk++;
        s_art_tries++;
        /* the folder cover on the last embedded try (per folder if unknown) */
        *folder = unknown || s_art_tries >= ART_TRIES || s_art_trk >= al->n_tracks;
        return true;
    }
    return false;
}

static bool step_art(uint32_t t0)
{
    static lib_album_t al;
    static char path[256];
    while (HAL_GetTick() - t0 < SLICE_MS) {
        if (s_art_job) {
            uint32_t used = HAL_GetTick() - t0;
            int r = artcache_job_step(SLICE_MS > used ? SLICE_MS - used : 1u);
            if (!r) return true;                        /* next lap       */
            s_art_job = false;
            if (r > 0) {                                /* album done     */
                bool unknown = !strcmp(al.name, "Unknown album");
                if (!unknown) { s_art_alb++; s_art_trk = s_art_tries = 0; }
            }
            continue;
        }
        if (s_art_alb >= s_hdr.n_albums) {
            FIL f;
            if (f_open(&f, F_ARTDONE, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) {
                (void)wr(&f, &s_hdr.sig, sizeof s_hdr.sig);
                f_close(&f);
            }
            s_art_force = false;
            s_step = S_NONE;
            pl_event(PLE_ART_PASS, (uint16_t)artcache_stats()->written);
            if (artcache_stats()->failed) pl_event(PLE_ART_FAILS, (uint16_t)artcache_stats()->failed);
            return true;
        }
        if (!library_album(s_art_alb, &al)) return false;
        uint32_t key;
        bool folder;
        if (!art_next_candidate(&al, &key, path, &folder)) {
            s_art_alb++; s_art_trk = s_art_tries = 0;
            continue;
        }
        s_art_job = artcache_job_start(path, key, folder, &s_ar, sizeof s_ar);
        if (!s_art_job && folder && strcmp(al.name, "Unknown album")) {
            s_art_alb++; s_art_trk = s_art_tries = 0;  /* nothing found  */
        }
        return true;                                    /* one open/lap   */
    }
    return true;
}

/* 2.9.1: on a new card (or at boot), an index from an older firmware or
 * an unfinished art pass asks for the update screen by itself.          */
static void mount_check(void)
{
    s_seen_mount = settings_mount_seq();
    FIL f;
    lib_hdr_t h;
    if (f_open(&f, F_TRACKS, FA_READ) != FR_OK) return;
    bool ok = rd_at(&f, 0, &h, sizeof h);
    f_close(&f);
    if (!ok || h.magic != LIB_MAGIC) return;
    if (h.version != LIB_VERSION ||
        (settings_get()->album_art && art_done_sig() != h.sig)) library_request();
}

void library_service(void)
{
    if (s_step == S_NONE && settings_mounted() && s_seen_mount != settings_mount_seq())
        mount_check();
    if (s_step == S_NONE && s_art_check && s_state == LIB_READY && settings_mounted()) {
        s_art_check = false;
        s_build_seq = settings_mount_seq();    /* this mount; art_begin()  */
        (void)art_begin();                     /* checks the index header  */
    }
    if (s_step == S_NONE) return;
    /* Card changed or went away mid-build: drop it, re-request later.    */
    if (s_step != S_CHECK && (settings_mount_seq() != s_build_seq || !settings_mounted())) {
        if (s_step == S_ART) { art_stop(); s_step = S_NONE; s_art_check = true; return; }
        close_build_files();
        s_step = S_NONE;
        s_state = LIB_IDLE;
        return;
    }
    if (s_step > S_CHECK && !s_excl) return;          /* parked: screen  */
    uint32_t t0 = HAL_GetTick();
    bool ok = true;
    switch (s_step) {
    case S_CHECK:       ok = step_check();          break;
    case S_ORGANISE:    ok = step_organise(t0);     break;
    case S_TAGS:        ok = step_tags(t0);         break;
    case S_SORT:        ok = step_sort();           break;
    case S_WRITE:       ok = step_write(t0);        break;
    case S_ALBAZ:       ok = step_albaz();          break;
    case S_SONGS_READ:  ok = step_songs_read(t0);   break;
    case S_SONGS_WRITE: ok = step_songs_write();    break;
    case S_PATHS_READ:  ok = step_paths_read(t0);   break;
    case S_PATHS_WRITE: ok = step_paths_write();    break;
    case S_GLYPHS:      ok = step_glyphs(t0);       break;
    case S_FINISH:      ok = step_finish();         break;
    case S_ART:         ok = step_art(t0);          break;
    default: break;
    }
    if (!ok) {
        if (s_step == S_ART) {                  /* the index is fine     */
            art_stop();
            s_step = S_NONE;
            return;
        }
        fail();
    }
}

/* ---- readers --------------------------------------------------------------------- */

bool library_track(uint32_t idx, lib_track_t *out)
{
    FIL *f = reader(RF_TRACKS);
    if (!f || idx >= s_hdr.count) return false;
    return rd_at(f, sizeof(lib_hdr_t) + idx * sizeof *out, out, sizeof *out);
}

bool library_track_path(uint32_t idx, char *path, uint32_t len)
{
    FIL *f = reader(RF_TRACKS);
    if (!f || idx >= s_hdr.count || !len) return false;
    uint32_t n = len < 256 ? len : 256;
    if (!rd_at(f, sizeof(lib_hdr_t) + idx * sizeof(lib_track_t), path, n)) return false;
    path[n - 1] = '\0';
    return path[0] != '\0';
}

bool library_artist(uint32_t idx, lib_artist_t *out)
{
    FIL *f = reader(RF_ARTISTS);
    if (!f || idx >= s_hdr.n_artists) return false;
    return rd_at(f, idx * sizeof *out, out, sizeof *out);
}

bool library_album(uint32_t idx, lib_album_t *out)
{
    FIL *f = reader(RF_ALBUMS);
    if (!f || idx >= s_hdr.n_albums) return false;
    return rd_at(f, idx * sizeof *out, out, sizeof *out);
}

bool library_album_az(uint32_t pos, uint32_t *album_idx)
{
    FIL *f = reader(RF_ALBAZ);
    uint16_t v;
    if (!f || pos >= s_hdr.n_albums || !rd_at(f, pos * 2u, &v, 2)) return false;
    *album_idx = v;
    return true;
}

bool library_song_az(uint32_t pos, uint32_t *track_idx)
{
    FIL *f = reader(RF_SONGAZ);
    uint16_t v;
    if (!f || pos >= s_hdr.count || !rd_at(f, pos * 2u, &v, 2)) return false;
    *track_idx = v;
    return true;
}

bool library_title_for_path(const char *path, char *title, uint32_t len)
{
    FIL *f = reader(RF_PATHS);
    if (!f || !s_hdr.count) return false;
    uint32_t h = fnv_up(path);
    /* lower bound of h                                                   */
    uint32_t lo = 0, hi = s_hdr.count;
    path_ent_t e;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (!rd_at(f, mid * sizeof e, &e, sizeof e)) return false;
        if (e.hash < h) lo = mid + 1; else hi = mid;
    }
    static lib_track_t t;
    for (uint32_t i = lo; i < s_hdr.count; i++) {
        if (!rd_at(f, i * sizeof e, &e, sizeof e) || e.hash != h) break;
        if (library_track(e.idx, &t) && path_eq(t.path, path)) {
            strncpy(title, t.title, len - 1);
            title[len - 1] = '\0';
            return true;
        }
    }
    return false;
}
