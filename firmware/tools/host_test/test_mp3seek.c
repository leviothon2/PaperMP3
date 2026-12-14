/* 3.1.0 host test: MP3 length without a scan, seeks through the seek map and
 * byte jumps, and the map's export/import - audio/decoder.c with the real
 * FatFs on a RAM disk, against MP3 files made by ffmpeg (run_mp3seek.sh).
 *
 * For each file:
 *   1. open: the length estimate against the true length (full decode);
 *   2. a full decode gives the reference (left channel, top 16 bits);
 *   3. fresh open, 40 seeks in random order: where it lands, whether the
 *      audio there is the reference sample for sample, and how many bytes
 *      each seek read from the card (3.0 read up to the whole file);
 *   4. play half the file, then 30 x "back 10 s": bytes per seek;
 *   5. export the map, reopen, import, seek deep: bytes and exactness.
 * Files whose position can only be estimated (VBR, no map yet) are checked
 * for continuity and the size of the position error instead.              */
#include "decoder.h"
#include "diag.h"
#include "ff.h"
#include "diskio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---- RAM disk ---- */
static uint32_t SECTORS;
static uint8_t *disk;
static uint64_t bytes_read;
DSTATUS disk_initialize(BYTE d) { (void)d; return 0; }
DSTATUS disk_status(BYTE d) { (void)d; return 0; }
DRESULT disk_read(BYTE d, BYTE *b, LBA_t s, UINT n) { (void)d; memcpy(b, disk + (uint64_t)s * 512u, n * 512u); bytes_read += n * 512u; return RES_OK; }
DRESULT disk_write(BYTE d, const BYTE *b, LBA_t s, UINT n) { (void)d; memcpy(disk + (uint64_t)s * 512u, b, n * 512u); return RES_OK; }
DRESULT disk_ioctl(BYTE d, BYTE c, void *b)
{
    (void)d;
    if (c == GET_SECTOR_COUNT) *(LBA_t *)b = SECTORS;
    if (c == GET_SECTOR_SIZE) *(WORD *)b = 512;
    if (c == GET_BLOCK_SIZE) *(DWORD *)b = 1;
    return RES_OK;
}
DWORD get_fattime(void) { return 0; }

/* ---- firmware stubs ---- */
volatile uint32_t g_diag_step;
static unsigned kicks;
void diag_wd_kick(void) { kicks++; }

static void copy_in(const char *host, const char *card)
{
    FILE *h = fopen(host, "rb");
    FIL f;
    if (!h || f_open(&f, card, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { printf("copy %s failed\n", host); exit(2); }
    static uint8_t buf[1 << 16];
    size_t n;
    UINT bw;
    while ((n = fread(buf, 1, sizeof buf, h)) > 0) f_write(&f, buf, (UINT)n, &bw);
    f_close(&f);
    fclose(h);
}

static int32_t pcm[4096 * 2];
static int16_t *ref;                 /* left channel, whole file           */
static uint64_t ref_n;
static uint32_t rate;

static uint64_t rnd_state = 12345;
static uint32_t rnd(void) { rnd_state = rnd_state * 6364136223846793005ull + 1442695040888963407ull; return (uint32_t)(rnd_state >> 33); }

/* Where in the reference does this audio sit? Search +-12 s around `near`. */
static int64_t locate(const int16_t *got, uint32_t n, uint64_t near)
{
    int64_t best = -1; uint64_t bestd = UINT64_MAX;
    int64_t lo = (int64_t)near - 12 * (int64_t)rate, hi = (int64_t)near + 12 * (int64_t)rate;
    if (lo < 0) lo = 0;
    if (hi + n > (int64_t)ref_n) hi = (int64_t)ref_n - n;
    for (int64_t p = lo; p <= hi; p++) {
        uint64_t d = 0;
        for (uint32_t i = 0; i < n && d < bestd; i += 4) { int v = got[i] - ref[p + i]; d += (uint64_t)(v < 0 ? -v : v); }
        if (d < bestd) { bestd = d; best = p; }
    }
    return best;
}

/* Seek, read 2048 frames, compare. Returns |position error| in frames.  */
static int64_t check_seek(uint32_t ms, bool want_exact, uint64_t *bytes, int *exact_out)
{
    uint64_t b0 = bytes_read;
    bool ok = dec_seek_ms(ms);
    *bytes = bytes_read - b0;
    if (!ok) { CHECK(0, "seek %u ms failed", ms); return -1; }
    uint64_t at = (uint64_t)dec_tell_ms() * rate / 1000u;
    /* dec_tell_ms is in ms; the exact frame is below - read and locate    */
    uint32_t got = 0;
    while (got < 2048) { uint32_t k = dec_read(pcm + got * 2, 2048 - got); if (!k) break; got += k; }
    static int16_t g[2048];
    for (uint32_t i = 0; i < got; i++) g[i] = (int16_t)(pcm[i * 2] >> 16);
    if (got < 2048) { *exact_out = 1; return 0; }        /* at the very end */
    uint64_t target = (uint64_t)ms * rate / 1000u;
    /* exact? the audio must be the reference from the target frame on    */
    int exact = target + 2048 <= ref_n && !memcmp(g, ref + target, 2048 * sizeof(int16_t));
    *exact_out = exact;
    if (exact) return 0;
    int64_t where = locate(g, 2048, at);
    if (where < 0) { CHECK(0, "seek %u ms: audio not found near %llu", ms, (unsigned long long)at); return -1; }
    /* the position reported must match where the audio really is          */
    int64_t rep_err = (int64_t)at - where;
    if (rep_err < 0) rep_err = -rep_err;
    /* an exact file must land exactly; an estimate (VBR, nothing in the
     * map yet) is allowed to be off - measured below as the error        */
    if (want_exact) {
        CHECK(rep_err <= (int64_t)rate / 1000 * 2, "seek %u ms: reports %llu, audio is at %lld", ms,
              (unsigned long long)at, (long long)where);
        CHECK(0, "seek %u ms: not exact (target %llu, audio at %lld)", ms, (unsigned long long)target, (long long)where);
    }
    return rep_err;
}

static void test_file(const char *host, const char *card, char kind)
{
    bool cbr_exact = kind == '1';
    printf("%s\n", host);
    copy_in(host, card);
    dec_info_t info;
    uint64_t b0 = bytes_read;
    CHECK(dec_open(card, &info), "open");
    uint64_t open_bytes = bytes_read - b0;
    rate = info.sample_rate;
    /* full decode = reference */
    free(ref);
    uint64_t cap = (uint64_t)info.duration_ms * rate / 1000u * 11u / 10u + 1000000u;
    ref = malloc(cap * sizeof(int16_t));
    if (!ref) { printf("no memory\n"); exit(2); }
    ref_n = 0;
    uint32_t k;
    uint8_t mapbuf[DEC_SEEKMAP_MAX];
    while (ref_n + 4096 <= cap && (k = dec_read(pcm, 4096)) > 0) {
        for (uint32_t i = 0; i < k; i++) ref[ref_n + i] = (int16_t)(pcm[i * 2] >> 16);
        ref_n += k;
    }
    uint32_t mlen_full = dec_seekmap_export(mapbuf, sizeof mapbuf);
    dec_close();
    uint32_t true_ms = (uint32_t)(ref_n * 1000u / rate);
    double len_err = 100.0 * ((double)info.duration_ms - true_ms) / true_ms;
    printf("  length %u ms, estimate %u ms (%+.2f %%), open read %llu KB, map after a play-through: %u B\n",
           true_ms, info.duration_ms, len_err, (unsigned long long)(open_bytes / 1024), mlen_full);
    CHECK(len_err < 3.0 && len_err > -3.0, "length estimate off by %.2f %%", len_err);
    if (cbr_exact) CHECK(len_err < 0.1 && len_err > -0.1, "CBR length should be exact (%.3f %%)", len_err);
    CHECK(open_bytes < 400u * 1024u, "open read %llu KB", (unsigned long long)(open_bytes / 1024));

    /* random seeks on a fresh open (no map yet) */
    CHECK(dec_open(card, &info), "reopen");
    uint64_t maxb = 0, sumb = 0; int nexact = 0; int64_t maxerr = 0;
    for (int i = 0; i < 40; i++) {
        uint32_t ms = i == 0 ? 0 : i == 1 ? true_ms - 3000 : rnd() % (true_ms - 2000);
        uint64_t b; int ex;
        int64_t e = check_seek(ms, cbr_exact, &b, &ex);
        nexact += ex;
        if (e > maxerr) maxerr = e;
        if (b > maxb) maxb = b;
        sumb += b;
    }
    printf("  40 random seeks: %d exact, worst error of the reported position %.2f s, read max %llu KB / mean %llu KB\n",
           nexact, (double)maxerr / rate, (unsigned long long)(maxb / 1024), (unsigned long long)(sumb / 40 / 1024));
    CHECK(maxb < 3u * 1024u * 1024u, "a seek read %llu KB", (unsigned long long)(maxb / 1024));
    /* VBR with a Xing TOC: within 6 s; VBR with no header at all (rare -
     * LAME always writes one): within 15 s until the map has the spot     */
    CHECK(maxerr <= (kind == '2' ? 15 : 6) * (int64_t)rate, "position error %.2f s", (double)maxerr / rate);
    if (cbr_exact) CHECK(nexact == 40, "only %d of 40 seeks exact", nexact);
    dec_close();

    /* play to the middle, then "back 10 s" x30 */
    CHECK(dec_open(card, &info), "reopen 2");
    uint64_t half = ref_n / 2, done = 0;
    while (done < half && (k = dec_read(pcm, 4096)) > 0) done += k;
    uint32_t pos = dec_tell_ms();
    maxb = 0; int ex_all = 1;
    for (int i = 0; i < 30; i++) {
        pos = pos > 10000 ? pos - 10000 : 0;
        uint64_t b; int ex;
        check_seek(pos, true, &b, &ex);
        ex_all &= ex;
        if (b > maxb) maxb = b;
        pos = dec_tell_ms();
    }
    printf("  30 x back 10 s from the middle: all exact %d, read max %llu KB\n", ex_all, (unsigned long long)(maxb / 1024));
    CHECK(maxb < 2u * 1024u * 1024u, "back 10 s read %llu KB", (unsigned long long)(maxb / 1024));
    /* forward +30 s x20 */
    maxb = 0; ex_all = 1;
    for (int i = 0; i < 20; i++) {
        pos = dec_tell_ms() + 30000;
        if (pos > true_ms - 3000) break;
        uint64_t b; int ex;
        check_seek(pos, false, &b, &ex);
        ex_all &= ex;
        if (b > maxb) maxb = b;
    }
    printf("  +30 s jumps: all exact %d, read max %llu KB\n", ex_all, (unsigned long long)(maxb / 1024));
    uint32_t mlen = dec_seekmap_export(mapbuf, sizeof mapbuf);
    dec_close();

    /* reopen with the saved map: a deep resume */
    CHECK(dec_open(card, &info), "reopen 3");
    CHECK(mlen && dec_seekmap_import(mapbuf, mlen), "import map (%u B)", mlen);
    uint64_t b; int ex;
    uint32_t deep = (uint32_t)((uint64_t)true_ms * 4 / 10);
    check_seek(deep, true, &b, &ex);
    printf("  resume at %u s with the saved map: exact %d, read %llu KB\n", deep / 1000, ex, (unsigned long long)(b / 1024));
    CHECK(ex, "resume with map not exact");
    CHECK(b < 2u * 1024u * 1024u, "resume read %llu KB", (unsigned long long)(b / 1024));
    /* a map from another file is refused */
    mapbuf[4] ^= 1;
    CHECK(!dec_seekmap_import(mapbuf, mlen), "foreign map accepted");
    dec_close();
    f_unlink(card);
}

int main(int argc, char **argv)
{
    SECTORS = 1024u * 1024u;                       /* 512 MB */
    disk = calloc((size_t)SECTORS, 512);
    FATFS fs;
    MKFS_PARM opt = { FM_EXFAT, 0, 0, 0, 32768 };
    static uint8_t work[32768];
    if (f_mkfs("", &opt, work, sizeof work) != FR_OK || f_mount(&fs, "", 1) != FR_OK) { printf("mkfs failed\n"); return 2; }
    for (int i = 1; i + 1 < argc; i += 2) {
        char card[64];
        snprintf(card, sizeof card, "/t%d.mp3", i);
        test_file(argv[i], card, argv[i + 1][0]);   /* 1 CBR, 0 VBR+TOC, 2 VBR bare */
    }
    printf(fails ? "MP3 SEEK HOST TEST FAILED (%d)\n" : "MP3 SEEK HOST TEST PASSED\n", fails);
    return fails != 0;
}
