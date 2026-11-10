/**
 * @file    settings.c
 * @brief   Tiny key=value settings file on the SD card.
 *
 * Writes are deferred: settings_save() only marks the data dirty and the
 * superloop's settings_poll() writes it 5 s after the first unsaved
 * change (so a stream of changes still lands at least every 5 s). v1 skipped the
 * write when the 5 s throttle was active and never retried, so the last
 * change before power-off (e.g. a volume tweak, the resume point) was
 * usually lost. settings_flush() forces the write (sleep, USB MSC hand-off).
 */
#include "settings.h"
#include "power.h"
#include "playlist.h"
#include "board.h"
#include "diag.h"
#include "../drivers/npm1300.h"
#include "../drivers/eink.h"
#include "../drivers/gfx.h"
#include "../drivers/cs43131.h"
#include "../audio/eq.h"
#include "fuelgauge.h"
#include "library.h"
#include "ff.h"
#include "stm32u5xx_hal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SETTINGS_PATH   "0:/settings.txt"
#define SAVE_PERIOD_MS  5000u

static FATFS      s_fs;
static bool       s_mounted;
static settings_t s_cfg = {
    .volume        = 40,
    .contrast      = 2,
    .anim_speed    = 1,
    .shuffle       = false,
    .repeat        = 0,
    .usb_default   = 0,
    .album_art     = true,
    .dark_mode     = false,
    .sleep_timeout = POWER_TIMEOUT_DEFAULT, /* 10 min                      */
    .charge_ma     = BATT_CHARGE_MA_DEFAULT,/* 350 mA = 0.5C NP-BJ1        */
    .shuffle_seed  = 0xC0FFEE42u,
    .gapless       = true,
    .eq_on         = false,
    .eq_preset     = 0,
    .text_size     = 0,
    .fuel_gauge    = false,
    .batt_mah      = 700,             /* Sony NP-BJ1                       */
};
static bool     s_dirty;
static uint32_t s_dirty_since;
static uint32_t s_mount_seq;

settings_t *settings_get(void) { return &s_cfg; }

/* 2.5.1: "Anim speed" also sets the partial waveform's drive length:
 * clean = stock 15 frames, normal 12, fast 10.                           */
const int8_t *settings_eq_gains(void)
{
    const int8_t *g = eq_preset_gains(s_cfg.eq_preset);
    return g ? g : s_cfg.eq_custom;
}

void settings_apply_eq(void)
{
    s_cfg.eq_on = s_cfg.eq_preset != 0;          /* preset 0 = "Off"      */
    eq_configure(s_cfg.eq_on, settings_eq_gains());
}

bool settings_remount_quiet(void)
{
    s_mounted = (f_mount(&s_fs, "0:", 1) == FR_OK);
    return s_mounted;
}

bool settings_mount(void)
{
    diag_step(STEP_SD_MOUNT);
    if (!settings_remount_quiet()) return false;
    settings_load();
    settings_apply();
    playlist_invalidate_scan();
    diag_log_to_sd();
    s_mount_seq++;
    return true;
}

uint32_t settings_mount_seq(void) { return s_mount_seq; }

void settings_apply(void)
{
    /* NTC mode first: it caps the charge current. Written only when it
     * is on or changes, so the default leaves the charger as before.    */
    if (s_cfg.no_thermistor || npm1300_no_ntc())
        npm1300_set_no_ntc(s_cfg.no_thermistor);
    if (s_cfg.no_thermistor && s_cfg.charge_ma > BATT_CHARGE_MA_NO_NTC_MAX)
        s_cfg.charge_ma = BATT_CHARGE_MA_NO_NTC_MAX;
    npm1300_set_charge_current(s_cfg.charge_ma);
    eink_set_contrast(s_cfg.contrast);
    settings_apply_eq();
    fuelgauge_enable(s_cfg.fuel_gauge, s_cfg.batt_mah);
    gfx_set_invert(s_cfg.dark_mode);
}

void settings_unmount(void)
{
    library_close();                    /* its open index files die too   */
    if (s_mounted) f_unmount("0:");
    s_mounted = false;
}

bool settings_mounted(void) { return s_mounted; }

static uint32_t to_u32(const char *v) { return (uint32_t)strtoul(v, NULL, 10); }

static void apply_kv(const char *k, const char *v)
{
    if      (!strcmp(k, "volume"))        s_cfg.volume = (uint8_t)atoi(v);
    else if (!strcmp(k, "contrast"))      s_cfg.contrast = (uint8_t)atoi(v);
    else if (!strcmp(k, "anim_speed"))    s_cfg.anim_speed = (uint8_t)atoi(v);
    else if (!strcmp(k, "shuffle"))       s_cfg.shuffle = atoi(v) != 0;
    else if (!strcmp(k, "repeat"))        s_cfg.repeat = (uint8_t)atoi(v);
    else if (!strcmp(k, "usb_default"))   s_cfg.usb_default = (uint8_t)atoi(v);
    else if (!strcmp(k, "album_art"))     s_cfg.album_art = atoi(v) != 0;
    else if (!strcmp(k, "dark_mode"))     s_cfg.dark_mode = atoi(v) != 0;
    else if (!strcmp(k, "sleep_timeout")) s_cfg.sleep_timeout = (uint8_t)atoi(v);
    else if (!strcmp(k, "charge_ma"))     s_cfg.charge_ma = (uint16_t)atoi(v);
    else if (!strcmp(k, "last_playlist")) {
        strncpy(s_cfg.last_playlist, v, sizeof s_cfg.last_playlist - 1);
        s_cfg.last_playlist[sizeof s_cfg.last_playlist - 1] = '\0';
    }
    else if (!strcmp(k, "last_track"))    s_cfg.last_track_idx = to_u32(v);
    else if (!strcmp(k, "last_pos_ms"))   s_cfg.last_pos_ms = to_u32(v);
    else if (!strcmp(k, "shuffle_seed"))  s_cfg.shuffle_seed = to_u32(v);
    else if (!strcmp(k, "last_shuffle"))  s_cfg.last_shuffle = atoi(v) != 0;
    else if (!strcmp(k, "gapless"))       s_cfg.gapless = atoi(v) != 0;
    else if (!strcmp(k, "eq_preset"))     s_cfg.eq_preset = (uint8_t)atoi(v);
    else if (!strcmp(k, "eq_custom")) {
        const char *p = v;
        for (int b = 0; b < 10 && *p; b++) {
            s_cfg.eq_custom[b] = (int8_t)strtol(p, (char **)&p, 10);
            while (*p == ',' || *p == ' ') p++;
        }
    }
    else if (!strcmp(k, "text_size"))     s_cfg.text_size = (uint8_t)atoi(v);
    else if (!strcmp(k, "fuel_gauge"))    s_cfg.fuel_gauge = atoi(v) != 0;
    else if (!strcmp(k, "batt_mah"))      s_cfg.batt_mah = (uint16_t)atoi(v);
    else if (!strcmp(k, "menu_refresh"))  s_cfg.menu_refresh = (uint8_t)atoi(v);
    else if (!strcmp(k, "no_thermistor")) s_cfg.no_thermistor = atoi(v) != 0;
    /* 2.5.0: the diagnostic keys of 2.4.x (codec_hp, grayscale,
     * full_refresh, panel_sleep) are ignored and dropped on the next save. */
}

static void clamp(void)
{
    if (s_cfg.volume > 100)   s_cfg.volume = 100;
    if (s_cfg.contrast > 4)   s_cfg.contrast = 4;
    if (s_cfg.anim_speed > 2) s_cfg.anim_speed = 2;
    if (s_cfg.repeat > 2)     s_cfg.repeat = 0;
    if (s_cfg.usb_default > 3) s_cfg.usb_default = 0;
    if (s_cfg.sleep_timeout >= POWER_TIMEOUT_COUNT)
        s_cfg.sleep_timeout = POWER_TIMEOUT_DEFAULT;
    if (s_cfg.charge_ma < 32 || s_cfg.charge_ma > 800)
        s_cfg.charge_ma = BATT_CHARGE_MA_DEFAULT;
    if (s_cfg.eq_preset >= EQ_PRESET_COUNT) s_cfg.eq_preset = 0;
    for (int b = 0; b < 10; b++) {
        if (s_cfg.eq_custom[b] >  EQ_GAIN_MAX) s_cfg.eq_custom[b] =  EQ_GAIN_MAX;
        if (s_cfg.eq_custom[b] < -EQ_GAIN_MAX) s_cfg.eq_custom[b] = -EQ_GAIN_MAX;
    }
    if (s_cfg.text_size > 2) s_cfg.text_size = 0;
    if (s_cfg.menu_refresh > 1) s_cfg.menu_refresh = 0;
    if (s_cfg.batt_mah < 100 || s_cfg.batt_mah > 10000) s_cfg.batt_mah = 700;
}

void settings_load(void)
{
    FIL f;
    if (!s_mounted || f_open(&f, SETTINGS_PATH, FA_READ) != FR_OK) return;

    char line[128];
    while (f_gets(line, sizeof line, &f)) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (line[0] == '#' || !line[0]) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        apply_kv(line, eq + 1);
    }
    f_close(&f);
    clamp();
}

/* v2.4.5: the whole file is formatted into one static buffer and written
 * with a single f_write - FatFs f_printf() is no longer used anywhere.  */
static char s_wbuf[1536];
static int  s_wlen;

static void put(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void put(const char *fmt, ...)
{
    if (s_wlen >= (int)sizeof s_wbuf - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s_wbuf + s_wlen, sizeof s_wbuf - (size_t)s_wlen, fmt, ap);
    va_end(ap);
    if (n > 0) s_wlen += n;
    if (s_wlen > (int)sizeof s_wbuf - 1) s_wlen = (int)sizeof s_wbuf - 1;
}

static void write_now(void)
{
    static FIL f;
    if (!s_mounted) return;
    diag_step(STEP_SETTINGS_WRITE);

    s_wlen = 0;
    put("# e-ink mp3 player settings (edit freely, one key=value per line)\n");
    put("volume=%u\n",        s_cfg.volume);
    put("contrast=%u\n",      s_cfg.contrast);
    put("anim_speed=%u\n",    s_cfg.anim_speed);
    put("shuffle=%u\n",       s_cfg.shuffle ? 1 : 0);
    put("repeat=%u\n",        s_cfg.repeat);
    put("usb_default=%u\n",   s_cfg.usb_default);
    put("album_art=%u\n",     s_cfg.album_art ? 1 : 0);
    put("dark_mode=%u\n",     s_cfg.dark_mode ? 1 : 0);
    put("# sleep_timeout: 0=2min 1=5min 2=10min 3=30min 4=1h 5=never\n");
    put("sleep_timeout=%u\n", s_cfg.sleep_timeout);
    put("# charge_ma: battery charge current 32..800 (NP-BJ1: 350 = 0.5C)\n");
    put("charge_ma=%u\n",     s_cfg.charge_ma);
    put("last_playlist=%s\n", s_cfg.last_playlist);
    put("last_track=%lu\n",   (unsigned long)s_cfg.last_track_idx);
    put("last_pos_ms=%lu\n",  (unsigned long)s_cfg.last_pos_ms);
    put("shuffle_seed=%lu\n", (unsigned long)s_cfg.shuffle_seed);
    put("last_shuffle=%u\n",  s_cfg.last_shuffle ? 1 : 0);
    put("gapless=%u\n",       s_cfg.gapless ? 1 : 0);
    put("# eq_preset: 0 Off 1 Bass 2 Warm 3 Bright 4 Vocal 5 Loudness 6 Custom\n");
    put("eq_preset=%u\n",     s_cfg.eq_preset);
    put("# eq_custom: dB for 31,62,125,250,500,1k,2k,4k,8k,16k Hz (-12..12)\n");
    put("eq_custom=%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
        s_cfg.eq_custom[0], s_cfg.eq_custom[1], s_cfg.eq_custom[2], s_cfg.eq_custom[3],
        s_cfg.eq_custom[4], s_cfg.eq_custom[5], s_cfg.eq_custom[6], s_cfg.eq_custom[7],
        s_cfg.eq_custom[8], s_cfg.eq_custom[9]);
    put("# text_size: 0 small, 1 medium, 2 large\n");
    put("text_size=%u\n",     s_cfg.text_size);
    put("# fuel_gauge: 1 = measure battery current for an accurate %% (uses a little power)\n");
    put("fuel_gauge=%u\n",    s_cfg.fuel_gauge ? 1 : 0);
    put("batt_mah=%u\n",      s_cfg.batt_mah);
    put("# menu_refresh: 0 gentle (menus change without a full flash), 1 classic\n");
    put("menu_refresh=%u\n",  s_cfg.menu_refresh);
    put("# no_thermistor: 1 = charge although the battery has no thermistor (max 350 mA)\n");
    put("no_thermistor=%u\n", s_cfg.no_thermistor ? 1 : 0);

    if (f_open(&f, SETTINGS_PATH, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
        return;
    UINT bw = 0;
    FRESULT wr = f_write(&f, s_wbuf, (UINT)s_wlen, &bw);
    if (f_close(&f) == FR_OK && wr == FR_OK && bw == (UINT)s_wlen) s_dirty = false;
}

void settings_save(void)
{
    /* Mark dirty; settings_poll() writes it out. SD writes stall the
     * decoder for a few ms, so they are batched.                         */
    if (!s_dirty) s_dirty_since = HAL_GetTick();
    s_dirty = true;
}

void settings_poll(void)
{
    if (s_dirty && HAL_GetTick() - s_dirty_since >= SAVE_PERIOD_MS)
        write_now();
}

void settings_flush(void)
{
    if (s_dirty) write_now();
}
