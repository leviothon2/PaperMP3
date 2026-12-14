/* Host test for 2.9.0's art cache, with the real FatFs on a RAM disk, the real library build
 * (app/library.c), tag parser (audio/tags.c), art cache (app/artcache.c) and picojpeg:
 *   - the library build is followed by the art pass; the index folder is hidden;
 *   - covers come from embedded APIC art, a folder cover.jpg (1/8-scale decode), a folder
 *     cover.png, per folder for untagged albums; 2.9.1: progressive JPEG and a thumbnail smaller
 *     than the art too;
 *   - 2.9.1: nothing runs past the check until the update screen grants exclusive use; a cover
 *     whose job never finished (crash) is skipped on the next pass and recorded;
 *   - the cached 130x130 gray matches the source image's tones;
 *   - playback's key (from a track's tags) finds the library's file, case-insensitively;
 *   - the arena is lent between builds, taken back (reclaim callback) before one starts, refused
 *     while one runs;
 *   - an interrupted pass (library_close) resumes; a remount with everything cached decodes
 *     nothing; a missing file is redone alone; a forced rebuild re-decodes everything. */
#include "library.h"
#include "playlist.h"
#include "settings.h"
#include "artcache.h"
#include "powerlab.h"
#include "decoder.h"
#include "dsd.h"
#include "textx.h"
#include "organise.h"
#include "tags.h"
#include "diag.h"
#include "ff.h"
#include "diskio.h"
#include "art_fixtures.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---- RAM disk ---- */
#define SECTORS 65536u                       /* 32 MB */
static uint8_t *disk;
DSTATUS disk_initialize(BYTE d) { (void)d; return 0; }
DSTATUS disk_status(BYTE d) { (void)d; return 0; }
DRESULT disk_read(BYTE d, BYTE *b, LBA_t s, UINT n) { (void)d; memcpy(b, disk + s * 512u, n * 512u); return RES_OK; }
DRESULT disk_write(BYTE d, const BYTE *b, LBA_t s, UINT n) { (void)d; memcpy(disk + s * 512u, b, n * 512u); return RES_OK; }
DRESULT disk_ioctl(BYTE d, BYTE c, void *b)
{
    (void)d;
    if (c == GET_SECTOR_COUNT) *(LBA_t *)b = SECTORS;
    if (c == GET_SECTOR_SIZE) *(WORD *)b = 512;
    if (c == GET_BLOCK_SIZE) *(DWORD *)b = 1;
    return RES_OK;
}

/* ---- firmware stubs ---- */
volatile uint32_t g_diag_step;
static uint32_t tick = 1000, mount_seq = 1;
uint32_t HAL_GetTick(void) { return tick++; }          /* 1 ms per look: slices end */
static settings_t cfg = { .album_art = true };
settings_t *settings_get(void) { return &cfg; }
bool settings_mounted(void) { return true; }
uint32_t settings_mount_seq(void) { return mount_seq; }
static int ev_pass = -1;
void pl_event(pl_event_t ev, uint16_t arg) { if (ev == PLE_ART_PASS) ev_pass = arg; }
dec_format_t dec_format_from_path(const char *p)
{
    const char *d = strrchr(p, '.');
    if (!d) return DEC_FMT_UNKNOWN;
    return !strcasecmp(d, ".mp3") ? DEC_FMT_MP3 : !strcasecmp(d, ".flac") ? DEC_FMT_FLAC :
           !strcasecmp(d, ".m4a") ? DEC_FMT_M4A : DEC_FMT_UNKNOWN;
}
/* 3.0.0 library check: a file called "*alac*" is Apple Lossless, "*he*" HE-AAC */
static const char *probe_err = "";
static bool probe_he;
bool dec_probe(const char *path)
{
    probe_he = strstr(path, "_he") != NULL;
    if (strstr(path, "alac")) { probe_err = "Apple Lossless"; return false; }
    return true;
}
const char *dec_last_error(void) { return probe_err; }
/* 3.1.0: podcast.c saves the decoder's MP3 seek map (none here)           */
uint32_t dec_seekmap_export(void *b, uint32_t m) { (void)b; (void)m; return 0; }
bool dec_seekmap_import(const void *b, uint32_t l) { (void)b; (void)l; return false; }
uint32_t dec_seekmap_changes(void) { return 0; }
bool dec_last_was_he(void) { return probe_he; }
bool dsd_open(const char *path, dsd_info_t *i) { (void)path; i->rate = DSD_64; return true; }
void dsd_close(void) {}
bool usb_app_storage_owned(void) { return false; }

/* ---- card ---- */
static void put_bin(const char *path, const void *d, unsigned n)
{
    FIL f; UINT bw;
    if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { CHECK(0, "create %s", path); return; }
    f_write(&f, d, n, &bw);
    f_close(&f);
}

static uint8_t *frame(uint8_t *p, const char *id, const void *d, uint32_t n)
{
    memcpy(p, id, 4);
    p[4] = (uint8_t)(n >> 24); p[5] = (uint8_t)(n >> 16); p[6] = (uint8_t)(n >> 8); p[7] = (uint8_t)n;
    p[8] = p[9] = 0;
    memcpy(p + 10, d, n);
    return p + 10 + n;
}
static uint8_t *text(uint8_t *p, const char *id, const char *s)
{
    uint8_t b[128]; b[0] = 0; size_t n = strlen(s); memcpy(b + 1, s, n);
    return frame(p, id, b, (uint32_t)n + 1);
}
/* An "mp3": ID3v2.3 with the given frames (NULL = absent), then some bytes of "audio". */
static void mp3(const char *path, const char *title, const char *artist, const char *aartist,
                const char *album, const uint8_t *jpg, unsigned jn)
{
    static uint8_t buf[200000];
    uint8_t *p = buf + 10;
    if (title)   p = text(p, "TIT2", title);
    if (artist)  p = text(p, "TPE1", artist);
    if (aartist) p = text(p, "TPE2", aartist);
    if (album)   p = text(p, "TALB", album);
    if (jpg) {
        static uint8_t a[160000];
        unsigned k = 0;
        a[k++] = 0; memcpy(a + k, "image/jpeg", 11); k += 11; a[k++] = 3; a[k++] = 0;
        memcpy(a + k, jpg, jn); k += jn;
        p = frame(p, "APIC", a, k);
    }
    uint32_t sz = (uint32_t)(p - buf - 10);
    memcpy(buf, "ID3\x03\x00\x00", 6);
    buf[6] = (sz >> 21) & 0x7F; buf[7] = (sz >> 14) & 0x7F; buf[8] = (sz >> 7) & 0x7F; buf[9] = sz & 0x7F;
    memset(p, 0x55, 2000); p += 2000;
    put_bin(path, buf, (unsigned)(p - buf));
}

static char *slurp(const char *path)
{
    static char buf[8192];
    FIL f; UINT br = 0;
    buf[0] = 0;
    if (f_open(&f, path, FA_READ) == FR_OK) { f_read(&f, buf, sizeof buf - 1, &br); f_close(&f); }
    buf[br] = 0;
    return buf;
}

static uint32_t k_alpha, k_beta, k_loose, k_gamma, k_loose2;

/* What ui.c does: the update screen grants exclusive use while work waits for it. */
static void svc(void)
{
    if (library_wants_exclusive()) library_exclusive(true);
    library_service();
    if (!library_busy()) library_exclusive(false);
}

static void run_to_idle(const char *what)
{
    unsigned guard = 0;
    while ((library_busy() || library_state() == LIB_SCANNING || library_state() == LIB_BUILDING) &&
           guard++ < 2000000) svc();
    for (int idle = 0; idle < 4 && guard++ < 2000000;) {   /* checks run on later laps */
        svc();
        idle = library_busy() ? 0 : idle + 1;
    }
    CHECK(guard < 2000000, "%s: never finished", what);
    CHECK(library_state() == LIB_READY, "%s: state %d", what, library_state());
}

static int mean(const uint8_t *a, int x0, int y0, int w, int h)
{
    long s = 0;
    for (int y = y0; y < y0 + h; y++) for (int x = x0; x < x0 + w; x++) s += a[y * ART_SIZE + x];
    return (int)(s / (w * h));
}

static int reclaims;
static void reclaim(void) { reclaims++; }

int main(void)
{
    disk = calloc(SECTORS, 512);
    static FATFS fs; static BYTE work[4096];
    MKFS_PARM fmt = { FM_ANY, 0, 0, 0, 0 };
    CHECK(f_mkfs("0:", &fmt, work, sizeof work) == FR_OK, "mkfs");
    CHECK(f_mount(&fs, "0:", 1) == FR_OK, "mount");
    f_mkdir("0:/Music");
    f_mkdir("0:/Music/Alpha"); f_mkdir("0:/Music/Beta"); f_mkdir("0:/Music/Gamma");
    f_mkdir("0:/Music/Loose"); f_mkdir("0:/Music/Loose2");
    mp3("0:/Music/Alpha/01.mp3", "One", "Alpha", NULL, "First", grad300, sizeof grad300);
    mp3("0:/Music/Alpha/02.mp3", "Two", "Alpha", NULL, "First", NULL, 0);
    mp3("0:/Music/Beta/01.mp3", "Three", "Someone", "beta", "Second", NULL, 0);
    mp3("0:/Music/Beta/02.mp3", "Four", "Someone else", "Beta", "Second", NULL, 0);
    put_bin("0:/Music/Beta/cover.jpg", grad1100, sizeof grad1100);
    mp3("0:/Music/Gamma/01.mp3", "Five", "Gamma", NULL, "Third", prog300, sizeof prog300);
    f_mkdir("0:/Music/Delta"); f_mkdir("0:/Music/Eps");
    mp3("0:/Music/Delta/01.mp3", "Nine", "Delta", NULL, "Fourth", NULL, 0);
    put_bin("0:/Music/Delta/cover.png", png400, sizeof png400);
    mp3("0:/Music/Eps/01.mp3", "Ten", "Eps", NULL, "Fifth", thumb100, sizeof thumb100);
    mp3("0:/Music/Loose/a.mp3", "Six", "Loose", NULL, NULL, gray200, sizeof gray200);
    mp3("0:/Music/Loose/b.mp3", "Seven", "Loose", NULL, NULL, NULL, 0);
    mp3("0:/Music/Loose2/c.mp3", "Eight", "Loose", NULL, NULL, NULL, 0);

    k_alpha = artcache_key("Alpha", "First", "0:/Music/Alpha/01.mp3");
    k_beta  = artcache_key("BETA", "second", "0:/Music/Beta/01.mp3");    /* case-insensitive */
    k_gamma = artcache_key("Gamma", "Third", "0:/Music/Gamma/01.mp3");
    k_loose = artcache_key("Loose", "Unknown album", "0:/Music/Loose/a.mp3");
    k_loose2 = artcache_key("Loose", "", "/Music/Loose2/c.mp3");
    CHECK(k_loose == artcache_key("x", NULL, "/Music/Loose/b.mp3"), "untagged album: key = folder");
    CHECK(k_loose != k_loose2, "different folders, same key");

    /* lending before any build: allowed; the build takes it back first */
    library_set_arena_reclaim(reclaim);
    void *ws = library_arena_lend(104000);
    CHECK(ws != NULL, "arena not lent while idle");
    CHECK(library_arena_lend(200000) == NULL, "arena lent beyond its size");

    library_request();
    library_service();                                   /* S_CHECK: full build */
    CHECK(reclaims == 1, "reclaim not called before the build (%d)", reclaims);
    CHECK(library_arena_lend(1000) == NULL, "arena lent during a build");
    /* 2.9.1: parked until the update screen is up */
    for (int i = 0; i < 50; i++) library_service();
    lib_build_info_t bi;
    library_build_info(&bi);
    CHECK(library_wants_exclusive() && bi.phase == LIB_PHASE_SONGS && bi.done == 0,
          "build ran without the update screen (phase %u, done %u)", bi.phase, (unsigned)bi.done);
    run_to_idle("first build");
    CHECK(library_track_count() == 10, "tracks %u", (unsigned)library_track_count());

    FILINFO fi;
    CHECK(f_stat("0:/.eplayer", &fi) == FR_OK && (fi.fattrib & AM_HID), "index folder not hidden");
    CHECK(artcache_exists(k_alpha), "embedded art not cached");
    CHECK(artcache_exists(k_beta), "folder cover not cached");
    CHECK(artcache_exists(k_loose), "untagged folder art not cached");
    CHECK(artcache_exists(k_gamma), "progressive JPEG not cached");
    CHECK(!artcache_exists(k_loose2), "art out of nothing");
    uint32_t k_delta = artcache_key("Delta", "Fourth", ""), k_eps = artcache_key("Eps", "Fifth", "");
    CHECK(artcache_exists(k_delta), "folder cover.png not cached");
    CHECK(artcache_exists(k_eps), "100 px thumbnail not cached");
    CHECK(artcache_stats()->written == 6, "written %u", (unsigned)artcache_stats()->written);
    CHECK(ev_pass == 6, "art pass event %d", ev_pass);

    static uint8_t a[ART_SIZE * ART_SIZE];
    CHECK(artcache_load(k_alpha, a), "load alpha");
    int l = mean(a, 0, 0, 8, ART_SIZE), r = mean(a, ART_SIZE - 8, 0, 8, ART_SIZE), m = mean(a, ART_SIZE / 2 - 4, 0, 8, ART_SIZE);
    CHECK(l < 30 && r > 225 && m > 100 && m < 155, "alpha gradient %d %d %d", l, m, r);
    CHECK(artcache_load(k_beta, a), "load beta");
    int t = mean(a, 0, 0, ART_SIZE, 8), b = mean(a, 0, ART_SIZE - 8, ART_SIZE, 8);
    CHECK(t > 225 && b < 30, "beta (reduce mode) gradient top %d bottom %d", t, b);
    CHECK(artcache_load(k_gamma, a), "load gamma");
    l = mean(a, 0, 0, 8, ART_SIZE); r = mean(a, ART_SIZE - 8, 0, 8, ART_SIZE);
    CHECK(l < 30 && r > 225, "gamma (progressive) gradient %d %d", l, r);
    CHECK(artcache_load(k_delta, a), "load delta");
    t = mean(a, 0, 0, ART_SIZE, 8); b = mean(a, 0, ART_SIZE - 8, ART_SIZE, 8);
    CHECK(t > 225 && b < 30, "delta (PNG) gradient top %d bottom %d", t, b);
    CHECK(artcache_load(k_eps, a), "load eps");
    int white = 0;
    for (int i = 0; i < ART_SIZE * ART_SIZE; i++) white += a[i] == 0xFF;
    l = mean(a, 0, 0, 8, ART_SIZE); r = mean(a, ART_SIZE - 8, 0, 8, ART_SIZE);
    CHECK(l < 30 && r > 220 && white < ART_SIZE * 4, "thumbnail enlarged badly (%d %d, %d white)", l, r, white);
    CHECK(artcache_load(k_loose, a), "load loose");
    int g = mean(a, 0, 0, ART_SIZE, ART_SIZE);
    CHECK(g > 118 && g < 138, "flat gray %d", g);

    /* playback's key, from the track's own tags */
    track_tags_t tg;
    CHECK(tags_read("0:/Music/Beta/02.mp3", &tg, NULL), "tags");
    CHECK(artcache_key_for(&tg, "0:/Music/Beta/02.mp3") == k_beta, "playback key differs from the library's");
    CHECK(tags_read("0:/Music/Loose/b.mp3", &tg, NULL), "tags");
    CHECK(artcache_key_for(&tg, "0:/Music/Loose/b.mp3") == k_loose, "untagged playback key");
    tags_art_t loc;
    CHECK(tags_read("0:/Music/Alpha/01.mp3", &tg, &loc) && tg.has_art && loc.len == sizeof grad300,
          "APIC location (len %u)", (unsigned)loc.len);

    /* idle again: lending works */
    reclaims = 0;
    CHECK(library_arena_lend(104000) != NULL, "arena not lent after the pass");

    /* remount, nothing changed: no build, no decode */
    mount_seq++;
    library_request();
    run_to_idle("remount");
    CHECK(reclaims == 0, "remount with a valid index reclaimed the arena");
    CHECK(library_arena_lend(104000) != NULL, "arena after remount");

    /* a cover file goes missing (and the done marker): only it is redone */
    char p[40];
    snprintf(p, sizeof p, "0:/.eplayer/art/%08lX.gra", (unsigned long)k_beta);
    CHECK(f_unlink(p) == FR_OK, "unlink %s", p);
    f_unlink("0:/.eplayer/art/done");
    mount_seq++;
    library_request();
    run_to_idle("one missing");
    CHECK(reclaims == 1, "art pass did not reclaim the arena");
    CHECK(artcache_exists(k_beta) && artcache_stats()->written == 1,
          "missing cover redone alone (written %u)", (unsigned)artcache_stats()->written);

    /* interrupted pass: library_close mid-way keeps READY and resumes */
    library_rebuild();
    unsigned guard = 0;
    while (!(library_busy() && library_state() == LIB_READY) && guard++ < 2000000) svc();
    svc(); svc();
    library_close();
    CHECK(library_state() == LIB_READY && !library_busy(), "close during the art pass");
    run_to_idle("resume");
    CHECK(artcache_exists(k_alpha) && artcache_exists(k_beta) && artcache_exists(k_loose), "after resume");

    /* boot resume path: the index is trusted from the card (stale mount number) and an unfinished
     * pass (no done marker, one cover missing) must run to the end, not restart every lap */
    reclaims = 0;
    CHECK(library_arena_lend(104000) != NULL, "lend before the unmount");
    library_close();                                     /* unmount (sleep, USB) */
    snprintf(p, sizeof p, "0:/.eplayer/art/%08lX.gra", (unsigned long)k_alpha);
    CHECK(f_unlink(p) == FR_OK, "unlink alpha");
    f_unlink("0:/.eplayer/art/done");
    mount_seq++;
    CHECK(library_try_cached(), "cached index not accepted");
    CHECK(library_arena_lend(104000) == NULL, "arena lent with an art check pending");
    run_to_idle("boot resume");
    CHECK(artcache_exists(k_alpha) && artcache_stats()->written == 1 && reclaims == 1,
          "boot resume pass (written %u, reclaims %d)", (unsigned)artcache_stats()->written, reclaims);

    /* forced rebuild: every cover decoded again */
    library_rebuild();
    run_to_idle("forced");
    CHECK(artcache_stats()->written == 6, "forced rebuild wrote %u", (unsigned)artcache_stats()->written);

    /* 2.9.1: a cover job that never ended (crash / hang + reboot keys) is skipped next time */
    snprintf(p, sizeof p, "0:/.eplayer/art/%08lX.gra", (unsigned long)k_delta);
    CHECK(f_unlink(p) == FR_OK, "unlink delta");
    static uint32_t crash_ws[30000];
    CHECK(artcache_job_start("0:/Music/Delta/01.mp3", k_delta, true, crash_ws, sizeof crash_ws), "job start");
    /* ... and the device resets here: no abort, no step */
    f_unlink("0:/.eplayer/art/done");
    mount_seq++;
    library_request();
    run_to_idle("after crash");
    CHECK(!artcache_exists(k_delta), "crashed cover was tried again");
    FIL sf; uint32_t sk = 0; UINT sbr = 0;
    CHECK(f_open(&sf, "0:/.eplayer/art/skip", FA_READ) == FR_OK && f_read(&sf, &sk, 4, &sbr) == FR_OK &&
          sbr == 4 && sk == k_delta, "skip list holds %08lX", (unsigned long)sk);
    f_close(&sf);
    CHECK(artcache_take_crashed() == 0, "crash record not cleared");

    /* album art off: no pass */
    cfg.album_art = false;
    f_unlink("0:/.eplayer/art/done");
    mount_seq++;
    library_request();
    run_to_idle("art off");
    CHECK(library_arena_lend(104000) != NULL, "art off: arena");

    /* ---- 3.0.0: library check, Play all list, glyph file, Sort Music folder ---- */
    cfg.album_art = false;
    mp3("0:/Music/Alpha/03_alac.m4a", "Lossless", "Alpha", NULL, "First", NULL, 0);
    /* the ID3 frames here are Latin-1, so the Japanese goes in the file name (U+5B87) */
    mp3("0:/Music/Alpha/04_he \xE5\xAE\x87.m4a", "He", "Alpha", NULL, "First", NULL, 0);
    /* the font pack arrives inside a firmware update file in /Firmware */
    f_mkdir("0:/Firmware");
    {
        FILE *pf = fopen("fontpack_test.bin", "rb");
        CHECK(pf != NULL, "fontpack_test.bin (run.sh makes it)");
        if (pf) {
            static uint8_t bun[600000];
            unsigned n = (unsigned)fread(bun + 16384, 1, sizeof bun - 16384 - 32, pf);
            fclose(pf);
            memset(bun, 0x5A, 16384);                        /* the "image"  */
            uint32_t tr[5] = { 16384, 16384, n, 0, 0 };
            memcpy(&tr[3], bun + 16384 + 28, 4);             /* pack id      */
            memcpy(bun + 16384 + n, "EPLYFONTPACK", 12);
            memcpy(bun + 16384 + n + 12, tr, 20);
            put_bin("0:/Firmware/eink_mp3_test_bundle.bin", bun, 16384 + n + 32);
        }
    }
    mount_seq++;
    playlist_invalidate_scan();                          /* what a mount does */
    library_request();
    run_to_idle("library check");
    CHECK(library_track_count() == 11, "check: tracks %u (one hidden)", (unsigned)library_track_count());
    lib_report_t rep;
    CHECK(library_report(&rep) && rep.fail[LIB_R_ALAC] == 1 && rep.he_aac == 1, "report counts");
    CHECK(library_report_pending(), "report waits for OK");
    library_report_ack();
    CHECK(!library_report_pending(), "OK clears the report");
    char why[40], pth[256];
    CHECK(library_problem(0, why, sizeof why, pth, sizeof pth) && !strcmp(why, "Apple Lossless") &&
          strstr(pth, "03_alac"), "problems.txt: %s %s", why, pth);
    const char *pa = library_playall_path();
    CHECK(pa != NULL, "checked Play all list");
    if (pa) {
        char *s = slurp(pa);
        CHECK(!strstr(s, "03_alac") && strstr(s, "04_he") && !strncmp(s, "#sig ", 5), "Play all list content");
    }
    FILINFO gfi;
    CHECK(f_stat(TEXTX_PACK, &gfi) == FR_OK, "font pack copied out of the update file");
    CHECK(f_stat(TEXTX_GLYPHS, &gfi) == FR_OK, "glyph file made");
    gfx_xglyph_t xg;
    CHECK(textx_glyph(&font_ui14, 0x5B87, &xg) && xg.width >= 10, "glyph for U+5B87 from the card");
    CHECK(!textx_glyph(&font_ui14, 0x4E00, &xg), "a character not in use is not in the file");
    /* the same problems again: no new OK needed */
    mount_seq++;
    playlist_invalidate_scan();
    library_rebuild();
    run_to_idle("same problems");
    CHECK(!library_report_pending(), "same problems, already OK'd: no screen");

    /* Sort Music folder */
    cfg.auto_organise = true;
    mp3("0:/Music/loose one.mp3", "Loose", "New Artist", NULL, "New Album", NULL, 0);
    f_mkdir("0:/Playlists");
    put_bin("0:/Playlists/p.m3u", "#EXTM3U\n/Music/loose one.mp3\n", 30);
    mount_seq++;
    playlist_invalidate_scan();
    library_request();
    run_to_idle("sort");
    CHECK(f_stat("0:/Music/New Artist/New Album/loose one.mp3", &gfi) == FR_OK, "loose file sorted");
    CHECK(f_stat("0:/Music/loose one.mp3", &gfi) != FR_OK, "loose file gone from /Music");
    CHECK(strstr(slurp("0:/Playlists/p.m3u"), "/Music/New Artist/New Album/loose one.mp3") != NULL,
          "playlist follows the move");
    CHECK(library_report(&rep) && rep.organised == 1, "report: %u sorted", (unsigned)rep.organised);
    CHECK(library_track_count() == 12, "sorted file in the library (%u)", (unsigned)library_track_count());

    printf(fails ? "LIBRARY ART HOST TEST FAILED (%d)\n" : "LIBRARY ART HOST TEST PASSED\n", fails);
    return fails != 0;
}
