/**
 * @file    settings.h
 * @brief   User settings + resume state, stored on the SD card as
 *          /settings.txt (user-transferable; internal flash stays
 *          read-only at runtime - flash_budget.md).
 */
#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t  volume;            /* 0..100                                  */
    uint8_t  contrast;          /* 0..4, e-ink drive bias                  */
    uint8_t  anim_speed;        /* 0..2: partials per full refresh tier    */
    bool     shuffle;
    uint8_t  repeat;            /* 0 off, 1 all, 2 one                     */
    uint8_t  usb_default;       /* 0 ask, 1 MSC, 2 DAC, 3 charge-only      */
    bool     album_art;         /* show embedded art on Now Playing        */
    bool     dark_mode;         /* inverted colours (white on black)       */
    uint8_t  sleep_timeout;     /* index into power.c table (0..5, 5=never)*/
    uint16_t charge_ma;         /* battery charge current, 32..800 mA      */
    /* resume state ("play last played e.g. playlist 2 shuffle")           */
    char     last_playlist[64]; /* playlist file name, "" = all songs      */
    uint32_t last_track_idx;
    uint32_t last_pos_ms;
    uint32_t shuffle_seed;      /* order of the resumable shuffled list    */
    bool     last_shuffle;      /* was the resume context shuffled         */
    /* 2.6.0                                                               */
    bool     gapless;           /* seamless track changes                  */
    bool     eq_on;
    uint8_t  eq_preset;         /* 0..EQ_PRESET_COUNT-1 (6 = Custom)       */
    int8_t   eq_custom[10];     /* Custom curve, dB per band               */
    uint8_t  text_size;         /* 0 small (2.5 size), 1 medium, 2 large   */
    bool     fuel_gauge;        /* coulomb-counting battery % (optional)   */
    uint16_t batt_mah;          /* capacity for the fuel gauge             */
    /* 2.6.3                                                               */
    uint8_t  menu_refresh;      /* 0 gentle (no-flash menus), 1 classic    */
    /* 2.6.4                                                               */
    bool     no_thermistor;     /* force charging without an NTC           */
} settings_t;

/* Mount the SD volume AND treat it as a (possibly) new card: settings are
 * re-read from it and applied (charge rate, contrast, dark mode), the
 * "Play all" scan is marked stale and the mount counter moves, which the
 * UI watches to re-list playlists. Used at boot, card insert and after a
 * USB-storage session (the host may have edited the card).               */
bool settings_mount(void);
/* Wake from sleep with the same card: plain f_mount, nothing reloaded.  */
bool settings_remount_quiet(void);
void settings_unmount(void);            /* before SD power-off / USB MSC  */
bool settings_mounted(void);
uint32_t settings_mount_seq(void);
void settings_load(void);
void settings_apply(void);              /* push values into the drivers   */
void settings_save(void);               /* throttled, call freely         */
void settings_poll(void);               /* writes 5 s after the first
                                           unsaved change                 */
void settings_flush(void);              /* write now if anything pending  */
settings_t *settings_get(void);

/* Charge-rate choices offered in the UI (mA). 350 = 0.5C for the 700 mAh
 * Sony NP-BJ1; the higher steps are for larger replacement cells.        */
#define SETTINGS_CHARGE_OPTS   { 100, 200, 350, 500, 650, 800 }
#define SETTINGS_CHARGE_COUNT  6u

/* Push the EQ curve from the settings into the audio path.            */
void settings_apply_eq(void);
/* Current EQ gains (preset table or the Custom curve).                 */
const int8_t *settings_eq_gains(void);

#endif /* SETTINGS_H */
