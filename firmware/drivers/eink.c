/**
 * @file    eink.c
 * @brief   The player's panel calls on top of the InkBoy driver fork.
 *
 * One ssd1681 device, one owner (this file), one drive:
 *
 *   fast_display_full() once (InkBoy's vendor full refresh: reset,
 *   register LUT + EOPT/gate/source/VCOM, both RAMs, 0xC7), then
 *   fast_display_update() scans. The driver's own rules apply unchanged:
 *   at most 2402 activations per power-on and a clean refresh every 2400
 *   scans; this file renews the session (close, open, clean refresh)
 *   before either limit is reached.
 *
 * 2.8.0: the factory (OTP) waveforms are gone - boot screen, fault
 * recovery, USB modes and sleep all use the register waveforms, which
 * proved stable on the glass. That also drops the OTP code from the
 * driver and the second frame buffer the classic drive diffed against.
 *
 * 2.9.0: InkBoy's grayscale drive is back for album art. Its 104 KB plan
 * lives in memory lent by the library (its build arena, idle outside
 * builds); a session runs in one drive mode, so:
 *   - the switch to grayscale happens at the first refresh that shows art
 *     (one clean refresh), and the session then stays grayscale for every
 *     screen - outside the art view the planner drives plain black/white;
 *   - when the library needs its arena back (rebuild, art pass) the
 *     session ends and the next refresh starts a dithered one;
 *   - "Art grayscale" off ends it the same way.
 * Ink pulses and the halo setting apply to the dithered drive only.
 *
 * Lessons taken over from the display-test firmware:
 *   - a BUSY timeout or SPI error is a fault, not "fail soft": the device
 *     is closed (deep sleep attempt, OE low, pins low) and re-opened from a
 *     hardware reset a few seconds later; after two failed attempts the
 *     +3.3 V rail is cycled by power.c when nothing else needs it;
 *   - the audio pump and USB stack run from the driver's wait loops
 *     (BUSY waits and millisecond delays), never from inside an SPI
 *     transfer.
 */
#include "eink.h"
#include "board.h"
#include "diag.h"
#include "ssd1681_fast/ssd1681_fast.h"
#include "ssd1681_fast/ssd1681_port.h"
#include "inkboy/fast_display.h"
#include "inkboy/drive_counters.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "stm32u5xx_hal.h"

#include <string.h>

#define FB_BYTES  SSD1681_FRAME_BYTES
_Static_assert(EINK_FB_SIZE == SSD1681_FRAME_BYTES, "framebuffer = one SSD1681 plane");

/* Renew the session this many activations before the driver refuses. A
 * screen change is at most 8 pulses + 1 HOLD scan (+ halo), so 24 leaves
 * room for the burst that is running when the limit comes into view.    */
#define SESSION_RESERVE      24u
#define FAST_ANALOG_IDLE_MS  750u     /* InkBoy screen_service()          */
#define SHORT_ANALOG_IDLE_MS 150u     /* 2.8.0: after a single update     */
#define FAULT_RETRY_MS       3000u
#define FAULT_SLOW_RETRY_MS  30000u   /* after two failed attempts        */
#define HALO_PULSES          2u       /* display test default             */

static const char *TAG = "eink";

static uint8_t s_fb[FB_BYTES] __attribute__((aligned(4)));     /* gfx target        */

static ssd1681_handle_t s_dev;
static bool     s_rail_ok = true;     /* false between power_off/power_on  */
static bool     s_fast_session;       /* fast_display owns s_dev           */
static bool     s_session_due;        /* fast session to start in service  */
static bool     s_analog;             /* boosters left on by a scan        */
static uint32_t s_analog_t;
static uint16_t s_tail_ms = FAST_ANALOG_IDLE_MS;
static bool     s_next_short;         /* 2.8.0: next update is a one-off   */
static bool     s_short_ok;           /* ... and the short tail is enabled */
static uint8_t  s_ink = DITHER_PULSES_DEFAULT;

static bool     s_failed;
static bool     s_rail_tried;         /* one rail cycle per fault episode  */
static uint8_t  s_fail_tries;
static uint32_t s_fail_t;
static eink_stats_t s_stats;

/* 2.9.0 grayscale */
static bool        s_gray_on;            /* "Art grayscale" setting        */
static bool        s_session_gray;       /* the running session's mode     */
static void       *s_gray_ws;            /* lent planner memory            */
static void     *(*s_gray_lend)(size_t);
static void      (*s_gray_give_back)(void);
static const uint8_t *s_gray_packed;     /* NULL: no art on screen         */
static game_view_t s_gray_view;

static void (*s_hook)(void);
static bool   s_in_hook;
static void (*s_power_hook)(bool analog);
static bool   s_power_noted;

/* 2.8.0: tell power.c before the boosters start and after they stop
 * (BUCK1 PWM lease, panel time accounting). Only changes are passed on. */
void eink_set_power_hook(void (*hook)(bool analog)) { s_power_hook = hook; }
static void power_note(bool analog)
{
    if (analog == s_power_noted) return;
    s_power_noted = analog;
    if (s_power_hook) s_power_hook(analog);
}

/* ---- hooks ------------------------------------------------------------------ */

static void hook_trampoline(void)
{
    if (!s_hook || s_in_hook) return;
    uint32_t step = g_diag_step;
    s_in_hook = true;
    s_hook();
    s_in_hook = false;
    g_diag_step = step;
}

void eink_set_idle_hook(void (*hook)(void))
{
    s_hook = hook;
    ssd1681_port_set_busy_hook(hook ? hook_trampoline : NULL);
    port_set_idle_hook(hook ? hook_trampoline : NULL);
}

/* ---- device ----------------------------------------------------------------- */

static void note_timing(bool full)
{
    s_stats.last_busy_ms = (uint32_t)(ssd1681_last_timing.busy_us / 1000);
    if (full) s_stats.last_full_ms = s_stats.last_busy_ms;
    s_stats.scans = ssd1681_update_count(s_dev);
    s_stats.since_clean = ssd1681_since_clean(s_dev);
}

static void dev_close(void)
{
    fast_display_release();
    if (s_dev) (void)ssd1681_destroy(s_dev);    /* deep sleep, OE low, pins low */
    s_dev = NULL;
    power_note(false);
    s_fast_session = s_analog = s_session_due = s_session_gray = false;
}

/* ---- 2.9.0: grayscale workspace ------------------------------------------- */

static bool gray_ws_ensure(void)
{
    if (s_gray_ws) return true;
    if (!s_gray_on || !s_gray_lend) return false;
    size_t need = fast_display_gray_workspace_bytes();
    void *m = s_gray_lend(need);
    if (!m) return false;
    if (!fast_display_set_gray_workspace(m, need)) {
        if (s_gray_give_back) s_gray_give_back();
        return false;
    }
    s_gray_ws = m;
    return true;
}

/* The next session's mode: grayscale while enabled and memory is lent, if
 * art is on screen or the session being renewed already was grayscale.   */
static bool gray_wanted(void)
{
    return s_gray_on && (s_gray_packed || s_session_gray) && gray_ws_ensure();
}

static void gray_drop(bool give_back)
{
    uint32_t step = g_diag_step;
    diag_step(STEP_GRAY_SWITCH);
    if (s_session_gray) {                       /* the plan is going away  */
        s_fast_session = false;                 /* next refresh: dithered  */
        s_session_gray = false;
    }
    (void)fast_display_set_gray_workspace(NULL, 0);
    if (s_gray_ws && give_back && s_gray_give_back) s_gray_give_back();
    s_gray_ws = NULL;
    g_diag_step = step;
}

static void fault(esp_err_t err, const char *what)
{
    ESP_LOGE(TAG, "PANEL_FAULT,%s,%s", what, esp_err_to_name(err));
    dev_close();
    s_failed = true;
    s_fail_t = HAL_GetTick();
    s_stats.faults++;
}

static bool dev_open(void)
{
    if (s_dev) return true;
    if (!s_rail_ok || s_failed) return false;
    uint32_t step = g_diag_step;
    diag_step(STEP_EINK_WAKE);
    esp_err_t err = ssd1681_create(&s_dev);
    if (err == ESP_OK) err = ssd1681_power_on(s_dev);
    g_diag_step = step;
    if (err != ESP_OK) { fault(err, "open"); return false; }
    return true;
}

/* A session that is about to hit the driver's activation limit is closed;
 * the caller then starts from a clean refresh on a fresh device.          */
static bool near_limit(void)
{
    return s_dev && ssd1681_update_count(s_dev) + SESSION_RESERVE >= SSD1681_MAX_UPDATES;
}

static bool clean_margin_reached(void)
{
    return s_dev && ssd1681_update_count(s_dev) + 4u * SESSION_RESERVE >= SSD1681_MAX_UPDATES;
}

static void analog_off(void)
{
    if (!s_dev || !s_analog) return;
    ssd1681_timing_t t;
    esp_err_t err = ssd1681_analog_power(s_dev, false, &t);
    s_analog = false;
    power_note(false);
    if (err != ESP_OK) fault(err, "analog off");
}

/* ---- fast drive -------------------------------------------------------------- */

static bool fast_begin(void)
{
    /* A clean refresh on a device that is close to the driver's activation
     * limit (or was used a lot in the OTP profile) starts on a fresh one:
     * the counters only reset with the device, and a clean refresh that
     * leaves "clean due" standing would be asked for again at once.       */
    if (s_dev && (clean_margin_reached() ||
                  (!s_fast_session && ssd1681_update_count(s_dev) > 64u)))
        dev_close();
    if (!dev_open()) return false;
    const bool gray = gray_wanted();
    power_note(true);                           /* boosters about to run   */
    diag_step(STEP_EINK_FULL);
    esp_err_t err = fast_display_set_dither_pulses(s_ink, s_ink);
    diag_step(STEP_EINK_FULL_WAIT);
    if (gray) fast_display_set_gray_game_view(s_gray_packed, s_gray_view);
    if (err == ESP_OK)
        err = fast_display_full(s_dev, s_fb, gray ? DISPLAY_GRAYSCALE : DISPLAY_DITHERED);
    if (err != ESP_OK) { fault(err, gray ? "gray full" : "fast full"); return false; }
    if (gray != s_session_gray)
        ESP_LOGI(TAG, "PANEL_MODE,%s", gray ? "grayscale" : "dithered");
    s_session_gray = gray;
    s_fast_session = true;
    s_analog = s_session_due = false;
    power_note(false);                          /* the full ends analog-off */
    s_stats.sessions++;
    note_timing(true);
    return true;
}

static bool fast_scan(void)
{
    if (!s_analog) power_note(true);            /* boosters about to run   */
    diag_step(s_session_gray ? STEP_GRAY_SCAN : STEP_EINK_PARTIAL);
    esp_err_t err = fast_display_update(s_dev, s_fb);
    if (err != ESP_OK) { fault(err, "fast scan"); return false; }
    s_analog = true;
    s_analog_t = HAL_GetTick();
    note_timing(false);
    return true;
}

/* ---- public: refreshes ------------------------------------------------------- */

uint8_t *eink_framebuffer(void) { return s_fb; }

void eink_refresh_full(void)
{
    if (!s_rail_ok || s_failed) return;
    s_session_due = false;
    s_tail_ms = FAST_ANALOG_IDLE_MS;
    s_next_short = false;
    /* InkBoy's vendor full is the clean refresh; fast_begin() moves to a
     * fresh device when the activation limit is in view.                  */
    (void)fast_begin();
}

void eink_refresh_full_fast(void) { eink_refresh_full(); }

/* 2.8.0: the boot screen is the vendor full refresh too.                   */
void eink_boot_screen(void) { eink_refresh_full(); }

static void partial(void)
{
    if (!s_rail_ok || s_failed) return;
    /* The boosters' tail after this update: short for a lone update (the
     * Now Playing bar, the status bar), InkBoy's 750 ms otherwise, so a
     * key that keeps scrolling never waits for the boosters to restart.   */
    s_tail_ms = (s_next_short && s_short_ok) ? SHORT_ANALOG_IDLE_MS : FAST_ANALOG_IDLE_MS;
    s_next_short = false;

    /* 2.9.0: art on screen and the session is dithered: switch now (one
     * clean refresh) if the planner can have its memory.                  */
    bool to_gray = s_fast_session && !s_session_gray && s_gray_packed && gray_wanted();
    if (s_fast_session && !near_limit() && !to_gray) {
        (void)fast_scan();
        return;
    }
    /* Limit in view, or no session yet (boot, wake, after a fault): a
     * clean refresh starts a fresh one.                                   */
    eink_refresh_full();
}

void eink_refresh_partial(void)       { partial(); }
void eink_refresh_partial_clean(void) { partial(); }

void eink_refresh_partial_area(int x, int y, int w, int h)
{
    (void)x; (void)y; (void)w; (void)h;
    partial();
}

void eink_next_update_short(void) { s_next_short = true; }
void eink_set_short_tail(bool on) { s_short_ok = on; }
bool eink_analog_on(void) { return s_analog; }

bool eink_settling(void)
{
    return s_session_due || (s_fast_session && fast_display_pending(s_dev) != 0);
}

void eink_settle(void)
{
    unsigned guard = 0;
    while (eink_settling() && !s_failed && guard++ < 64u) (void)eink_service();
}

bool eink_clean_due(void)
{
    return s_fast_session && clean_margin_reached();
}

/* ---- public: service ----------------------------------------------------------- */

bool eink_service(void)
{
    uint32_t now = HAL_GetTick();

    if (s_failed) {
        /* Re-open from a hardware reset with a clean refresh: whether that
         * works decides whether the panel is back.                         */
        uint32_t wait = s_fail_tries < 2u ? FAULT_RETRY_MS : FAULT_SLOW_RETRY_MS;
        if (s_rail_ok && now - s_fail_t >= wait) {
            if (s_fail_tries < 255u) s_fail_tries++;
            s_failed = false;                   /* fast_begin() sets it again */
            if (fast_begin()) {
                ESP_LOGW(TAG, "PANEL_RECOVERED,try,%u", s_fail_tries);
                s_fail_tries = 0;
                s_rail_tried = false;
            }
        }
        return false;
    }
    if (!s_dev) return false;

    if (s_session_due) {
        (void)fast_begin();
        return eink_settling();
    }
    if (s_fast_session) {
        if (fast_display_pending(s_dev)) {
            if (near_limit()) eink_refresh_full();
            else (void)fast_scan();
            return eink_settling();
        }
        if (s_analog && now - s_analog_t >= s_tail_ms) analog_off();
    } else if (s_analog) {
        analog_off();
    }
    return false;
}

/* ---- public: power --------------------------------------------------------------- */

void eink_init(void)
{
    port_timer_init();                          /* 1 MHz clock for the driver */
    memset(s_fb, 0xFF, sizeof s_fb);            /* white                      */
    s_rail_ok = true;
    (void)dev_open();
}

void eink_sleep(void)
{
    /* The session (register LUT, RAM planes) lives in the controller;
     * closing it would cost a flashing refresh to get back. The boosters
     * are already off (eink_service); the controller idles at a few tens
     * of uA. Only a device left open without a session is closed.         */
    if (!s_dev || s_fast_session || s_session_due || s_failed) return;
    dev_close();
}

void eink_wake(void) { /* lazy: the next refresh re-opens the device */ }

bool eink_is_asleep(void) { return !s_dev; }

void eink_power_off(void)
{
    if (s_dev) eink_settle();
    dev_close();
    (void)ssd1681_port_power(false);            /* OE low, A side low        */
    s_rail_ok = false;
}

void eink_power_on(void)
{
    if (s_rail_ok && s_dev) return;
    s_rail_ok = true;
    if (s_failed) {                             /* retry at the next service */
        s_fail_tries = 0;
        s_fail_t = HAL_GetTick() - FAULT_RETRY_MS;
    }
}

/* ---- public: configuration ---------------------------------------------------------- */

void eink_set_ink(uint8_t pulses)
{
    if (pulses < 4u) pulses = 4u;
    if (pulses > DITHER_PULSES_MAX) pulses = DITHER_PULSES_MAX;
    s_ink = pulses;
    /* Applies to pixels that change from now on; no clean refresh needed. */
    (void)fast_display_set_dither_pulses(s_ink, s_ink);
}

void eink_set_halo(uint8_t radius)
{
    drive_counters_set_halo(radius > 2u ? 2u : radius, radius ? HALO_PULSES : 0u);
}

void eink_set_spi_fast(bool on) { ssd1681_port_allow_fast(on); }

/* ---- public: health ------------------------------------------------------------------- */

bool eink_failed(void) { return s_failed; }

bool eink_wants_rail_cycle(void) { return s_failed && s_fail_tries >= 2u && !s_rail_tried; }

void eink_rail_cycled(void)
{
    /* Once per fault: if the panel is still silent after a power-on reset,
     * it is retried every 30 s without taking the SD card down again.     */
    s_rail_tried = true;
    s_fail_tries = 0;
    s_fail_t = HAL_GetTick() - FAULT_RETRY_MS;  /* retry on the next service */
}

const eink_stats_t *eink_stats(void) { return &s_stats; }

/* ---- public: grayscale (2.9.0) ---------------------------------------------------------- */

void eink_gray_set_source(void *(*lend)(size_t), void (*give_back)(void))
{
    s_gray_lend = lend;
    s_gray_give_back = give_back;
}

void eink_gray_enable(bool on)
{
    if (s_gray_on == on) return;
    s_gray_on = on;
    if (!on) gray_drop(true);
}

void eink_gray_reclaim(void) { gray_drop(false); }

void eink_gray_view(const uint8_t *packed, uint8_t x, uint8_t y, uint8_t w, uint8_t h)
{
    s_gray_packed = packed;
    s_gray_view = (game_view_t){ x, y, w, h };
    fast_display_set_gray_game_view(packed, s_gray_view);
}

bool eink_gray_active(void) { return s_fast_session && s_session_gray; }
