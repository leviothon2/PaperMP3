/**
 * @file    powerlab.c
 * @brief   2.8.0-powerlab feature switches, counters, flight recorder,
 *          quarantine and the SD logs (see powerlab.h).
 */
#include "powerlab.h"
#include "settings.h"
#include "player.h"
#include "fuelgauge.h"
#include "usb_app.h"
#include "diag.h"
#include "../drivers/npm1300.h"
#include "ff.h"
#include "stm32u5xx_hal.h"

#include <stdio.h>
#include <string.h>

#define CSV_PATH        "0:/powerlab.csv"
#define LOG_PATH        "0:/powerlab.log"
#define CSV_PERIOD_MS   (5u * 60u * 1000u)
#define LOG_ROTATE      (64u * 1024u)

/* ---- names and parameter tables ---------------------------------------------- */

static const char *const k_names[PL_COUNT] = {
    [PL_LSLEEP]     = "Sleep between keys",
    [PL_CODEC_STBY] = "Codec standby",
    [PL_PWM_LEASE]  = "BUCK1 PWM on demand",
    [PL_PWM_LEAN]   = "PWM off in playback",
    [PL_CLK_CRUISE] = "Cruise clock",
    [PL_WFI_WAITS]  = "Sleep in waits",
    [PL_EINK_DMA]   = "Panel DMA",
    [PL_HSI48_GATE] = "HSI48 on demand",
    [PL_SHORT_TAIL] = "Short booster tail",
};

static const uint16_t k_pause_s[PL_PAUSE_COUNT]     = { 3, 5, 10, 30 };
static const uint8_t  k_progress_s[PL_PROGRESS_COUNT] = { 5, 8, 10 };
static const uint8_t  k_batt_s[PL_BATT_COUNT]       = { 1, 5, 10, 30 };
static const uint16_t k_tick_ms[PL_TICK_COUNT]      = { 250, 1000, 5000 };

const char *pl_name(pl_feature_t f) { return f < PL_COUNT ? k_names[f] : "?"; }

static uint16_t s_quarantine;

bool pl_on(pl_feature_t f)
{
    uint16_t bit = (uint16_t)(1u << f);
    return (settings_get()->lab_mask & bit) && !(s_quarantine & bit);
}

uint16_t pl_quarantined(void) { return s_quarantine; }

void pl_clear_quarantine(void)
{
    s_quarantine = 0;
    pl_event(PLE_QUARANTINE, 0xFFFFu);              /* = cleared            */
}

uint32_t pl_pause_off_ms(void)
{
    uint8_t i = settings_get()->pl_pause;
    return (uint32_t)k_pause_s[i < PL_PAUSE_COUNT ? i : 1] * 1000u;
}

uint32_t pl_progress_ms(void)
{
    uint8_t i = settings_get()->pl_progress;
    return (uint32_t)k_progress_s[i < PL_PROGRESS_COUNT ? i : 2] * 1000u;
}

uint32_t pl_batt_poll_ms(void)
{
    uint8_t i = settings_get()->pl_batt;
    return (uint32_t)k_batt_s[i < PL_BATT_COUNT ? i : 3] * 1000u;
}

uint32_t pl_lsleep_tick_ms(void)
{
    uint8_t i = settings_get()->pl_tick;
    return k_tick_ms[i < PL_TICK_COUNT ? i : 1];
}

const char *pl_param_text(int which, char *buf, int n)
{
    settings_t *c = settings_get();
    switch (which) {
    case PLP_PAUSE:    snprintf(buf, n, "%u s", (unsigned)(pl_pause_off_ms() / 1000u)); break;
    case PLP_PROGRESS: snprintf(buf, n, "%u s", (unsigned)(pl_progress_ms() / 1000u)); break;
    case PLP_BATT:     snprintf(buf, n, "%u s", (unsigned)(pl_batt_poll_ms() / 1000u)); break;
    case PLP_TICK:     snprintf(buf, n, "%u ms", (unsigned)pl_lsleep_tick_ms());       break;
    case PLP_CRUISE:   snprintf(buf, n, "%s", c->pl_cruise ? "AHB /4" : "48 MHz");     break;
    default:           snprintf(buf, n, "?");                                        break;
    }
    return buf;
}

void pl_param_next(int which)
{
    settings_t *c = settings_get();
    switch (which) {
    case PLP_PAUSE:    c->pl_pause    = (uint8_t)((c->pl_pause + 1u) % PL_PAUSE_COUNT);       break;
    case PLP_PROGRESS: c->pl_progress = (uint8_t)((c->pl_progress + 1u) % PL_PROGRESS_COUNT); break;
    case PLP_BATT:     c->pl_batt     = (uint8_t)((c->pl_batt + 1u) % PL_BATT_COUNT);         break;
    case PLP_TICK:     c->pl_tick     = (uint8_t)((c->pl_tick + 1u) % PL_TICK_COUNT);         break;
    case PLP_CRUISE:   c->pl_cruise   = (uint8_t)((c->pl_cruise + 1u) % PL_CRUISE_COUNT);     break;
    default: break;
    }
}

/* ---- flight recorder (.noinit: survives every reset that keeps RAM) ---------- */

#define RING_N      32u
#define RING_MAGIC  0x504C4142u           /* "PLAB"                            */
typedef struct { uint32_t t; uint16_t ev; uint16_t arg; } pl_rec_t;
typedef struct {
    uint32_t magic;
    uint32_t head;                        /* next slot (free-running)          */
    uint16_t mask;                        /* features active at the last event */
    uint16_t quarantine;
    uint8_t  clk, usb, player, pad;       /* context, refreshed every lap      */
    pl_rec_t r[RING_N];
} pl_ring_t;

static pl_ring_t s_ring __attribute__((section(".noinit")));
static pl_ring_t s_prev;                  /* the previous run's ring, for the log */
static bool      s_prev_ok;

static void log_queue(pl_event_t ev, uint16_t arg);

static uint16_t active_mask(void)
{
    return (uint16_t)(settings_get()->lab_mask & ~s_quarantine);
}

void pl_event(pl_event_t ev, uint16_t arg)
{
    uint32_t pm = __get_PRIMASK();
    __disable_irq();
    pl_rec_t *r = &s_ring.r[s_ring.head % RING_N];
    r->t   = HAL_GetTick();
    r->ev  = (uint16_t)ev;
    r->arg = arg;
    s_ring.head++;
    s_ring.mask = active_mask();
    s_ring.quarantine = s_quarantine;
    __set_PRIMASK(pm);
    /* Failures and quarantines also go to /powerlab.log.                  */
    switch (ev) {
    case PLE_CLK_FAIL: case PLE_PWM_FAIL: case PLE_HSI48_FAIL: case PLE_CODEC_FAIL:
    case PLE_DMA_FAIL: case PLE_QUARANTINE: case PLE_GOV_BOOST: case PLE_RTC_FAIL:
    case PLE_LS_NOSRC: case PLE_FEATURES:
    case PLE_TC_TAGS: case PLE_TC_ART: case PLE_TC_OPEN: case PLE_TC_DRAW: case PLE_TC_SETTLE:
    case PLE_ART_PASS: case PLE_ART_FAILS: case PLE_PANEL_GRAY:
    case PLE_USB_LOST: case PLE_USB_UNDERRUN:
        log_queue(ev, arg);
        break;
    default:
        break;
    }
}

static const char *ev_name(uint16_t ev)
{
    static const char *const n[PLE_COUNT] = {
        [PLE_BOOT] = "boot", [PLE_LS_ENTER] = "ls_in", [PLE_LS_EXIT] = "ls_out",
        [PLE_CLK_BOOST] = "boost", [PLE_CLK_CRUISE] = "cruise", [PLE_CLK_FAIL] = "clk_fail",
        [PLE_GOV_BOOST] = "gov_boost", [PLE_PWM_ON] = "pwm_on", [PLE_PWM_OFF] = "pwm_off",
        [PLE_PWM_FAIL] = "pwm_fail", [PLE_HSI48_ON] = "hsi48_on", [PLE_HSI48_OFF] = "hsi48_off",
        [PLE_HSI48_FAIL] = "hsi48_fail", [PLE_CODEC_STBY] = "codec_stby",
        [PLE_CODEC_WAKE] = "codec_wake", [PLE_CODEC_FAIL] = "codec_fail",
        [PLE_DMA_FAIL] = "dma_fail", [PLE_FEATURES] = "features", [PLE_QUARANTINE] = "quarantine",
        [PLE_HV] = "hv", [PLE_DEEP_SLEEP] = "deep_sleep", [PLE_DEEP_WAKE] = "deep_wake",
        [PLE_LS_NOSRC] = "ls_nosrc", [PLE_RTC_FAIL] = "rtc_fail",
        [PLE_TC_TAGS] = "track_tags_ms", [PLE_TC_ART] = "track_art_ms",
        [PLE_TC_OPEN] = "track_open_ms", [PLE_TC_DRAW] = "track_draw_ms",
        [PLE_TC_SETTLE] = "track_settle_ms", [PLE_ART_PASS] = "art_pass_written",
        [PLE_ART_FAILS] = "art_pass_failed", [PLE_PANEL_GRAY] = "panel_grayscale",
        [PLE_USB_LOST] = "usb_dac_packets_lost", [PLE_USB_UNDERRUN] = "usb_dac_underruns",
    };
    return (ev < PLE_COUNT && n[ev]) ? n[ev] : "?";
}

/* ---- counters ----------------------------------------------------------------- */

static pl_stats_t s_st;
static uint32_t   s_ls_total;
static uint32_t   s_boost_t, s_pwm_t, s_hsi_t, s_panel_t;
static bool       s_boost_on = true, s_pwm_on = true, s_hsi_on = true, s_panel_on;

pl_stats_t *pl_stats(void) { return &s_st; }

static void acc(bool *state, uint32_t *since, uint32_t *total, bool on)
{
    uint32_t now = HAL_GetTick();
    if (*state) *total += now - *since;
    *since = now;
    *state = on;
}

void pl_acc_boost(bool on) { acc(&s_boost_on, &s_boost_t, &s_st.boost_ms, on); }
void pl_acc_pwm(bool on)   { acc(&s_pwm_on, &s_pwm_t, &s_st.pwm_ms, on); }
void pl_acc_hsi48(bool on) { acc(&s_hsi_on, &s_hsi_t, &s_st.hsi48_ms, on); }
void pl_acc_panel(bool on) { acc(&s_panel_on, &s_panel_t, &s_st.panel_analog_ms, on); }

void pl_stats_flush(void)
{
    pl_acc_boost(s_boost_on);
    pl_acc_pwm(s_pwm_on);
    pl_acc_hsi48(s_hsi_on);
    pl_acc_panel(s_panel_on);
}

void pl_stats_reset(void)
{
    pl_stats_flush();
    memset(&s_st, 0, sizeof s_st);
    s_st.window_t0 = HAL_GetTick();
}

uint32_t pl_lsleep_total_ms(void) { return s_ls_total; }

/* power.c reports each light sleep here (pl_stats() is also written there). */
void pl_note_lsleep(uint32_t ms);
void pl_note_lsleep(uint32_t ms)
{
    s_st.ls_n++;
    s_st.ls_ms += ms;
    s_ls_total += ms;
    if (ms > s_st.ls_max_ms) s_st.ls_max_ms = ms;
}

/* ---- boot: previous ring + quarantine ----------------------------------------- */

static pl_feature_t step_feature(uint32_t step, bool *found)
{
    *found = true;
    switch (step) {
    case STEP_PL_LSLEEP: case STEP_PL_STOP2: case STEP_PL_WAKE: return PL_LSLEEP;
    case STEP_PL_CLOCK:       return PL_CLK_CRUISE;
    case STEP_PL_PWM:         return pl_on(PL_PWM_LEAN) ? PL_PWM_LEAN : PL_PWM_LEASE;
    case STEP_PL_HSI48:       return PL_HSI48_GATE;
    case STEP_PL_CODEC_STBY:
    case STEP_PL_CODEC_WAKE:  return PL_CODEC_STBY;
    case STEP_PL_EINK_DMA:    return PL_EINK_DMA;
    default: break;
    }
    *found = false;
    return PL_COUNT;
}

void pl_quarantine(pl_feature_t f)
{
    if (f >= PL_COUNT || (s_quarantine & (1u << f))) return;
    s_quarantine |= (uint16_t)(1u << f);
    pl_event(PLE_QUARANTINE, (uint16_t)f);
}

void pl_boot(void)
{
    s_prev_ok = (s_ring.magic == RING_MAGIC);
    if (s_prev_ok) s_prev = s_ring;
    memset(&s_ring, 0, sizeof s_ring);
    s_ring.magic = RING_MAGIC;
    s_st.window_t0 = HAL_GetTick();
    s_boost_t = s_pwm_t = s_hsi_t = s_panel_t = HAL_GetTick();
    /* A quarantine of the previous run is kept across a reset that kept RAM. */
    if (s_prev_ok) s_quarantine = s_prev.quarantine;

    if (diag_abnormal()) {
        const diag_info_t *d = diag_info();
        bool found = false;
        pl_feature_t f = step_feature(d->step, &found);
        if (found && (d->kind == DIAG_RESET_FAULT || d->kind == DIAG_RESET_ERROR ||
                      d->kind == DIAG_RESET_HANG || d->kind == DIAG_RESET_BROWNOUT) &&
            (s_prev_ok ? (s_prev.mask & (1u << f)) : true)) pl_quarantine(f);
        /* A brownout with a PWM saving active: the rail dipped. Take the
         * leanest saving back first.                                      */
        if (d->kind == DIAG_RESET_BROWNOUT && s_prev_ok) {
            if (s_prev.mask & (1u << PL_PWM_LEAN))       pl_quarantine(PL_PWM_LEAN);
            else if (s_prev.mask & (1u << PL_PWM_LEASE)) pl_quarantine(PL_PWM_LEASE);
        }
        /* The 2.4.1 signature: a fault inside a panel wait with WFI on.    */
        if ((d->kind == DIAG_RESET_FAULT || d->kind == DIAG_RESET_HANG) && s_prev_ok &&
            (s_prev.mask & (1u << PL_WFI_WAITS)) &&
            (d->step == STEP_EINK_PART_WAIT || d->step == STEP_EINK_FULL_WAIT ||
             d->step == STEP_EINK_PARTIAL || d->step == STEP_EINK_FULL))
            pl_quarantine(PL_WFI_WAITS);
    }
    pl_event(PLE_BOOT, active_mask());
}

/* ---- crash-log text ------------------------------------------------------------- */

void pl_context(uint8_t clk, uint8_t usb, uint8_t player)
{
    s_ring.clk = clk; s_ring.usb = usb; s_ring.player = player;
}

int pl_crash_text(char *buf, int n)
{
    static const char *const usb[] = { "off", "prompt", "msc", "dac", "charge" };
    static const char *const pst[] = { "stop", "play", "pause" };
    if (n <= 0) return 0;
    int w = snprintf(buf, (size_t)n, " | lab=%04X", active_mask());
    if (s_quarantine && w < n) w += snprintf(buf + w, (size_t)(n - w), " quarantined=%04X", s_quarantine);
    if (!s_prev_ok || w >= n) return w < n ? w : n - 1;
    w += snprintf(buf + w, (size_t)(n - w), " prev_lab=%04X ctx=clk:%s,usb:%s,player:%s ev=",
                  s_prev.mask, s_prev.clk ? "cruise" : "boost",
                  s_prev.usb < 5 ? usb[s_prev.usb] : "?", s_prev.player < 3 ? pst[s_prev.player] : "?");
    /* The last 12 events before the reset, oldest first: t(ms):name:arg.   */
    uint32_t cnt = s_prev.head < 12u ? s_prev.head : 12u;
    for (uint32_t i = 0; i < cnt && w < n - 1; i++) {
        const pl_rec_t *r = &s_prev.r[(s_prev.head - cnt + i) % RING_N];
        w += snprintf(buf + w, (size_t)(n - w), "%s%lu:%s:%u", i ? "," : "",
                      (unsigned long)r->t, ev_name(r->ev), r->arg);
    }
    return w < n ? w : n - 1;
}

int diag_extra_text(char *buf, int n) { return pl_crash_text(buf, n); }

/* ---- /powerlab.log (non-fatal events) ------------------------------------------ */

#define LOGQ_N 16u
static struct { uint32_t t; uint16_t ev, arg; } s_logq[LOGQ_N];
static volatile uint8_t s_logq_w, s_logq_r;

static void log_queue(pl_event_t ev, uint16_t arg)
{
    uint8_t next = (uint8_t)((s_logq_w + 1u) % LOGQ_N);
    if (next == s_logq_r) return;                      /* full: drop newest */
    s_logq[s_logq_w].t = HAL_GetTick();
    s_logq[s_logq_w].ev = (uint16_t)ev;
    s_logq[s_logq_w].arg = arg;
    s_logq_w = next;
}

static bool can_write(void)
{
    return settings_mounted() && !usb_app_storage_owned();
}

static bool append(const char *path, const char *text, int len, const char *header)
{
    static FIL f;
    uint32_t step = g_diag_step;
    diag_step(STEP_PL_LOG);
    bool ok = false;
    if (f_open(&f, path, FA_WRITE | FA_OPEN_APPEND) == FR_OK) {
        if (f_size(&f) > LOG_ROTATE) {                 /* keep the card tidy */
            f_close(&f);
            f_unlink(path);
            if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) goto out;
        }
        UINT bw = 0;
        if (header && f_size(&f) == 0) (void)f_write(&f, header, (UINT)strlen(header), &bw);
        FRESULT wr = f_write(&f, text, (UINT)len, &bw);
        ok = (f_close(&f) == FR_OK && wr == FR_OK && bw == (UINT)len);
    }
out:
    g_diag_step = step;
    return ok;
}

static void flush_log(void)
{
    static char line[128];
    while (s_logq_r != s_logq_w) {
        uint16_t ev = s_logq[s_logq_r].ev, arg = s_logq[s_logq_r].arg;
        char what[40];
        if (ev == PLE_QUARANTINE)
            snprintf(what, sizeof what, "%s", arg == 0xFFFFu ? "cleared" : pl_name((pl_feature_t)arg));
        else if (ev == PLE_FEATURES)
            snprintf(what, sizeof what, "%04X", arg);
        else
            snprintf(what, sizeof what, "%u", arg);
        int n = snprintf(line, sizeof line, "%lu ms fw=%s lab=%04X q=%04X %s %s\n",
                         (unsigned long)s_logq[s_logq_r].t, FW_VERSION, active_mask(),
                         s_quarantine, ev_name(ev), what);
        if (n <= 0 || !append(LOG_PATH, line, n < (int)sizeof line ? n : (int)sizeof line - 1, NULL))
            return;                                    /* retry next lap    */
        s_logq_r = (uint8_t)((s_logq_r + 1u) % LOGQ_N);
    }
}

/* ---- /powerlab.csv ---------------------------------------------------------------- */

static uint32_t s_csv_t;
static bool     s_csv_now;

static unsigned pct(uint32_t part, uint32_t whole)
{
    return whole ? (unsigned)((uint64_t)part * 1000u / whole) : 0u;   /* 0.1 % */
}

static void write_row(void)
{
    static char row[320];
    static const char *const hdr =
        "uptime_s,fw,lab,quarantine,state,vbat_mv,ibat_ma_x10,batt_pct,window_s,"
        "lsleep_pml,lsleep_n,lsleep_max_ms,wake_btn,wake_codec,wake_pmic,wake_rtc,wake_sdcd,wake_other,"
        "boost_pml,clk_switches,clk_fails,gov_boosts,pwm_pml,pwm_switches,pwm_fails,"
        "hsi48_pml,hsi48_starts,panel_analog_pml,codec_stby_n,codec_fails,dma_xfers,dma_fails\n";
    pl_stats_flush();
    uint32_t now = HAL_GetTick();
    uint32_t win = now - s_st.window_t0;
    uint16_t mv = 0;
    int32_t  ma_x10 = 0;
    (void)npm1300_fg_sample(&mv, &ma_x10);
    const char *st = player_state() == PLAYER_PLAYING ? "play" :
                     player_state() == PLAYER_PAUSED ? "pause" : "idle";
    int n = snprintf(row, sizeof row,
        "%lu,%s,%04X,%04X,%s,%u,%ld,%d,%lu,"
        "%u,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,"
        "%u,%lu,%lu,%lu,%u,%lu,%lu,"
        "%u,%lu,%u,%lu,%lu,%lu,%lu\n",
        (unsigned long)(now / 1000u), FW_VERSION, active_mask(), s_quarantine, st,
        mv, (long)ma_x10, fuelgauge_percent(), (unsigned long)(win / 1000u),
        pct(s_st.ls_ms, win), (unsigned long)s_st.ls_n, (unsigned long)s_st.ls_max_ms,
        (unsigned long)s_st.wake_btn, (unsigned long)s_st.wake_codec, (unsigned long)s_st.wake_pmic,
        (unsigned long)s_st.wake_rtc, (unsigned long)s_st.wake_sdcd, (unsigned long)s_st.wake_other,
        pct(s_st.boost_ms, win), (unsigned long)s_st.clk_switches, (unsigned long)s_st.clk_fails,
        (unsigned long)s_st.gov_boosts, pct(s_st.pwm_ms, win), (unsigned long)s_st.pwm_switches,
        (unsigned long)s_st.pwm_fails,
        pct(s_st.hsi48_ms, win), (unsigned long)s_st.hsi48_starts, pct(s_st.panel_analog_ms, win),
        (unsigned long)s_st.codec_stby_n, (unsigned long)s_st.codec_fails,
        (unsigned long)s_st.dma_xfers, (unsigned long)s_st.dma_fails);
    if (n <= 0) return;
    if (n >= (int)sizeof row) n = (int)sizeof row - 1;
    if (append(CSV_PATH, row, n, hdr)) pl_stats_reset();
}

void pl_write_row_now(void) { s_csv_now = true; }

void pl_features_changed(void)
{
    pl_event(PLE_FEATURES, active_mask());
    s_csv_now = true;
}

void pl_poll(void)
{
    if (!can_write()) return;
    if (s_logq_r != s_logq_w) flush_log();
    uint32_t now = HAL_GetTick();
    if (s_csv_now || now - s_csv_t >= CSV_PERIOD_MS) {
        s_csv_now = false;
        s_csv_t = now;
        write_row();
    }
}
