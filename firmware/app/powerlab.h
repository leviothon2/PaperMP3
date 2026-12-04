/**
 * @file    powerlab.h
 * @brief   2.8.0-powerlab: switchable power features, their counters, a
 *          flight recorder that survives resets, and automatic quarantine.
 *
 * Every power change of 2.8.0 can be switched off on its own from
 * Settings > Power lab, so each one can be measured (PPK2 or similar in
 * place of the battery) and blamed or cleared separately:
 *
 *   PL_LSLEEP      Stop 2 between key presses, picture left on the panel
 *   PL_CODEC_STBY  CS43131 crystal + CLKOUT off while the DAC is off
 *   PL_PWM_LEASE   nPM1300 BUCK1 forced PWM only while something needs it
 *   PL_PWM_LEAN    ... and not during steady playback either
 *   PL_CLK_CRUISE  two clock speeds: 160 MHz boost, 48 MHz cruise
 *   PL_WFI_WAITS   sleep (WFI) inside HAL_Delay, panel delays, BUSY waits
 *   PL_EINK_DMA    panel frame uploads by GPDMA, CPU asleep meanwhile
 *   PL_HSI48_GATE  48 MHz oscillator only while the SD card or USB use it
 *   PL_SHORT_TAIL  panel boosters off 150 ms after a single update
 *
 * Crash handling for everything new:
 *   - each feature sets its own breadcrumb step (diag.h STEP_PL_*), so a
 *     fault, brownout or Error_Handler inside it is named in crashlog.txt;
 *   - a 32-entry event ring in .noinit RAM keeps the last power events
 *     (sleep, wake source, clock switch, PWM, codec, DMA...) across the
 *     reset; it is appended to the crash line together with the feature
 *     mask that was active;
 *   - quarantine: if the previous run died inside a feature (by its step,
 *     or a brownout while a PWM saving was on), that feature is switched
 *     off at boot and stays off until it is re-enabled on the lab page;
 *   - non-fatal failures (clock switch refused, DMA timeout, codec crystal
 *     not starting, cruise clock too slow...) are counted, shown on the
 *     lab page and appended to /powerlab.log;
 *   - /powerlab.csv gets a row every 5 minutes and on every change made
 *     on the lab page: time, features, battery, and the share of time each
 *     mechanism was active since the previous row.
 */
#ifndef POWERLAB_H
#define POWERLAB_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    PL_LSLEEP = 0,
    PL_CODEC_STBY,
    PL_PWM_LEASE,
    PL_PWM_LEAN,
    PL_CLK_CRUISE,
    PL_WFI_WAITS,
    PL_EINK_DMA,
    PL_HSI48_GATE,
    PL_SHORT_TAIL,
    PL_COUNT
} pl_feature_t;

/* Everything on except the lean PWM variant (it trades brownout margin for
 * current during playback, so it is opted into on the lab page).         */
#define PL_MASK_ALL      ((uint16_t)((1u << PL_COUNT) - 1u))
#define PL_MASK_DEFAULT  ((uint16_t)(PL_MASK_ALL & ~(1u << PL_PWM_LEAN)))

/* Feature active right now: enabled in the settings and not quarantined. */
bool pl_on(pl_feature_t f);
const char *pl_name(pl_feature_t f);
uint16_t pl_quarantined(void);
void pl_clear_quarantine(void);
/* Switch a feature off for now and show it as quarantined (crash at boot,
 * or a failure the feature is the likely cause of).                      */
void pl_quarantine(pl_feature_t f);

/* ---- parameters (settings, index into the tables in powerlab.c) -------- */
uint32_t pl_pause_off_ms(void);        /* paused this long: DAC + SAI off  */
uint32_t pl_progress_ms(void);         /* Now Playing bar step             */
uint32_t pl_batt_poll_ms(void);        /* battery icon + fuel gauge period */
uint32_t pl_lsleep_tick_ms(void);      /* light-sleep heartbeat            */
const char *pl_param_text(int which, char *buf, int n);
enum { PLP_PAUSE, PLP_PROGRESS, PLP_BATT, PLP_TICK, PLP_CRUISE, PLP_COUNT };
void pl_param_next(int which);
#define PL_PAUSE_COUNT     4u
#define PL_PROGRESS_COUNT  3u
#define PL_BATT_COUNT      4u
#define PL_TICK_COUNT      3u
#define PL_CRUISE_COUNT    2u          /* 0 PLL 48 MHz range 3, 1 AHB /4   */

/* ---- events (flight recorder) ------------------------------------------ */
typedef enum {
    PLE_BOOT = 1, PLE_LS_ENTER, PLE_LS_EXIT, PLE_CLK_BOOST, PLE_CLK_CRUISE,
    PLE_CLK_FAIL, PLE_GOV_BOOST, PLE_PWM_ON, PLE_PWM_OFF, PLE_PWM_FAIL,
    PLE_HSI48_ON, PLE_HSI48_OFF, PLE_HSI48_FAIL, PLE_CODEC_STBY, PLE_CODEC_WAKE,
    PLE_CODEC_FAIL, PLE_DMA_FAIL, PLE_FEATURES, PLE_QUARANTINE, PLE_HV,
    PLE_DEEP_SLEEP, PLE_DEEP_WAKE, PLE_LS_NOSRC, PLE_RTC_FAIL,
    /* 2.9.0: track-change timing (ms), art pass, panel drive mode         */
    PLE_TC_TAGS, PLE_TC_ART, PLE_TC_OPEN, PLE_TC_DRAW, PLE_TC_SETTLE,
    PLE_ART_PASS, PLE_ART_FAILS, PLE_PANEL_GRAY,
    PLE_USB_LOST, PLE_USB_UNDERRUN,       /* 2.9.3 USB DAC; unused 2.9.5   */
    PLE_COUNT
} pl_event_t;
void pl_event(pl_event_t ev, uint16_t arg);

/* ---- counters ------------------------------------------------------------ */
typedef struct {
    uint32_t window_t0;             /* HAL tick the window started         */
    uint32_t ls_n, ls_ms, ls_max_ms;
    uint32_t wake_btn, wake_codec, wake_pmic, wake_rtc, wake_sdcd, wake_other;
    uint32_t clk_switches, clk_fails, boost_ms, gov_boosts;
    uint32_t pwm_ms, pwm_switches, pwm_fails;
    uint32_t hsi48_ms, hsi48_starts, hsi48_fails;
    uint32_t panel_analog_ms;
    uint32_t codec_stby_n, codec_fails;
    uint32_t dma_xfers, dma_fails;
} pl_stats_t;
pl_stats_t *pl_stats(void);
void pl_stats_reset(void);
void pl_stats_flush(void);             /* bring the time totals up to now */
uint32_t pl_lsleep_total_ms(void);     /* since boot, for the fuel gauge   */

/* Time accounting helpers: call with the new state on every change.      */
void pl_acc_boost(bool on);
void pl_acc_pwm(bool on);
void pl_acc_hsi48(bool on);
void pl_acc_panel(bool on);

/* ---- lifecycle ------------------------------------------------------------- */
/* After diag_boot() and settings_boot(): keeps the previous run's event
 * ring for the crash log, then applies quarantine.                        */
void pl_boot(void);
/* Main loop (thread context, not from the e-ink idle hook): writes
 * /powerlab.log and /powerlab.csv when due.                                */
void pl_poll(void);
/* A setting changed on the lab page: log it and write a CSV row.          */
void pl_features_changed(void);
void pl_write_row_now(void);

/* Every main-loop lap: what was going on (kept in .noinit for the crash
 * line). clk 0 boost / 1 cruise, usb = usb_state_t, player = state.      */
void pl_context(uint8_t clk, uint8_t usb, uint8_t player);
/* Appended to the crash-log line by diag.c (see diag_extra_text there).   */
int pl_crash_text(char *buf, int n);

#endif /* POWERLAB_H */
