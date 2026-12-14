/**
 * @file    power.c
 * @brief   Inactivity sleep / wake orchestration (see power.h).
 *
 * Ordering matters on both edges:
 *
 *   sleep:  clear stale wake flags (they are set by every key press)
 *           player state -> SD (settings.txt)    needs SD + rail
 *           screen -> white (full refresh)        needs panel + rail
 *           panel deep-sleep, OE low, pins low    before the rail drops
 *           SD unmount + SDMMC off, pins analog   before the rail drops
 *           VDDUSB invalid                        before the rail drops
 *           codec: HP off, XTAL/CLKOUT off, only "plug" IRQ unmasked
 *           BUCK2 off (I2C task; PC3 low in the pin-control build)
 *           BUCK1 back to auto (PFM) mode
 *           Stop 2 loop (filters spurious / non-qualifying wakes); any
 *           wake source that fired during the steps above wakes at once
 *
 *   wake:   PLL back (160 MHz), swallow the button press that woke us
 *           BUCK1 forced PWM, BUCK2 on, wait for soft-start
 *           panel re-init, previous screen via PARTIAL refresh from white
 *           codec XTAL + CLKOUT back (SAI kernel clock)
 *           SD + FatFs remount; if the card's CID changed, the player
 *           drops the track instead of indexing a different card
 *           player re-opens the track (paused)
 */
#include "power.h"
#include "fuelgauge.h"
#include "library.h"
#include "settings.h"
#include "player.h"
#include "ui.h"
#include "usb_app.h"
#include "board.h"
#include "diag.h"
#include "../drivers/buttons.h"
#include "../drivers/eink.h"
#include "../drivers/sdcard.h"
#include "../drivers/cs43131.h"
#include "../drivers/npm1300.h"
#include "../drivers/sai_audio.h"
#include "../audio/audio_pipeline.h"
#include "powerlab.h"
#include "clock.h"
#include "freertos/FreeRTOS.h"
#include "stm32u5xx_hal.h"

void SystemClock_Config(void);
extern volatile bool g_codec_irq_pending;      /* stm32u5xx_it.c           */
extern volatile bool g_sd_cd_changed;

volatile uint32_t g_pwr_wake_flags;
volatile bool     g_pmic_irq_pending;           /* EXTI3, IRQ role only    */

/* 2.8.0: the RTC (LSI, 1 Hz calendar, 250 Hz sub-seconds, shadow
 * registers bypassed) runs in both builds: its wake-up timer is the
 * light-sleep heartbeat, its calendar times the sleeps.                  */
static RTC_HandleTypeDef s_rtc;
static bool     s_rtc_ok;
static bool     s_rail_on;
static uint32_t s_last_activity;
static void panel_power(bool analog);          /* 2.8.0, below             */

/* ---- timeout table --------------------------------------------------------- */

/* Long steps on purpose: every sleep costs one full white refresh going
 * down (the most expensive thing the panel does), so short timeouts that
 * cycle often can cost more than they save.                              */
static const struct { uint32_t ms; const char *label; } k_timeouts[POWER_TIMEOUT_COUNT] = {
    {   2u * 60000u, "2 min"  },
    {   5u * 60000u, "5 min"  },
    {  10u * 60000u, "10 min" },
    {  30u * 60000u, "30 min" },
    {  60u * 60000u, "1 hour" },
    {   0u,          "never"  },
};

uint32_t power_timeout_ms(uint8_t idx)
{
    return k_timeouts[idx < POWER_TIMEOUT_COUNT ? idx : POWER_TIMEOUT_DEFAULT].ms;
}

const char *power_timeout_label(uint8_t idx)
{
    return k_timeouts[idx < POWER_TIMEOUT_COUNT ? idx : POWER_TIMEOUT_DEFAULT].label;
}

/* ---- rail ------------------------------------------------------------------ */

void power_rail_3v3(bool on)
{
#if BOARD_PC3_PMIC_IRQ
    (void)npm1300_buck2(on);                    /* BUCK2 task over I2C     */
#else
    HAL_GPIO_WritePin(PWR_3V3_EN_PORT, PWR_3V3_EN_PIN,
                      on ? GPIO_PIN_SET : GPIO_PIN_RESET);
#endif
    if (on && !s_rail_on) HAL_Delay(PWR_3V3_SETTLE_MS);
    s_rail_on = on;
}

bool power_rail_3v3_is_on(void) { return s_rail_on; }

/* ---- init ------------------------------------------------------------------ */

static void park_unused_pins(void)
{
    GPIO_InitTypeDef g = { 0 };
    g.Mode = GPIO_MODE_ANALOG;
    g.Pull = GPIO_NOPULL;
    g.Pin = BOARD_NC_GPIOA; HAL_GPIO_Init(GPIOA, &g);
    g.Pin = BOARD_NC_GPIOB; HAL_GPIO_Init(GPIOB, &g);
    g.Pin = BOARD_NC_GPIOC; HAL_GPIO_Init(GPIOC, &g);
    g.Pin = BOARD_NC_GPIOH; HAL_GPIO_Init(GPIOH, &g);
}

static void rtc_init(void)
{
    __HAL_RCC_RTC_ENABLE();
    __HAL_RCC_RTCAPB_CLK_ENABLE();

    s_rtc.Instance            = RTC;
    s_rtc.Init.HourFormat     = RTC_HOURFORMAT_24;
    s_rtc.Init.AsynchPrediv   = 127;          /* LSI 32 kHz -> 250 Hz      */
    s_rtc.Init.SynchPrediv    = 249;          /* -> 1 Hz calendar          */
    s_rtc.Init.OutPut         = RTC_OUTPUT_DISABLE;
    s_rtc.Init.OutPutRemap    = RTC_OUTPUT_REMAP_NONE;
    s_rtc.Init.OutPutPolarity = RTC_OUTPUT_POLARITY_HIGH;
    s_rtc.Init.OutPutType     = RTC_OUTPUT_TYPE_OPENDRAIN;
    s_rtc.Init.OutPutPullUp   = RTC_OUTPUT_PULLUP_NONE;
    s_rtc.Init.BinMode        = RTC_BINARY_NONE;
    s_rtc.Init.BinMixBcdU     = RTC_BINARY_MIX_BCDU_0;
    s_rtc_ok = (HAL_RTC_Init(&s_rtc) == HAL_OK) &&
               (HAL_RTCEx_EnableBypassShadow(&s_rtc) == HAL_OK);

    HAL_NVIC_SetPriority(RTC_IRQn, 12, 0);
    HAL_NVIC_EnableIRQ(RTC_IRQn);
}

#define RTC_PREDIV_S  249u                      /* 250 Hz sub-second ticks */

/* Calendar as milliseconds (4 ms steps), good across one month wrap.     */
static uint32_t rtc_ms(void)
{
    uint32_t ssr, tr, dr, guard = 0;
    do {
        ssr = RTC->SSR; tr = RTC->TR; dr = RTC->DR;
    } while ((ssr != RTC->SSR || tr != RTC->TR) && ++guard < 8u);
    uint32_t sec = ((tr >> 4) & 7u) * 10u + (tr & 0xFu);
    uint32_t min = ((tr >> 12) & 7u) * 10u + ((tr >> 8) & 0xFu);
    uint32_t hr  = ((tr >> 20) & 3u) * 10u + ((tr >> 16) & 0xFu);
    uint32_t day = ((dr >> 4) & 3u) * 10u + (dr & 0xFu);
    uint32_t s   = ((day * 24u + hr) * 60u + min) * 60u + sec;
    uint32_t sub = ssr <= RTC_PREDIV_S ? (RTC_PREDIV_S - ssr) * 4u : 0u;
    return s * 1000u + sub;
}

static uint32_t rtc_elapsed(uint32_t from, uint32_t to)
{
    return to >= from ? to - from : to + 32u * 86400u * 1000u - from;
}

void power_early_init(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_GPIOH_CLK_ENABLE();

    GPIO_InitTypeDef g = { 0 };
#if BOARD_PC3_PMIC_IRQ
    /* PC3 = PMIC interrupt input (rising edge = VBUS event). Never driven
     * by the MCU in this role - the PMIC drives the net push-pull.       */
    g.Mode = GPIO_MODE_IT_RISING;
    g.Pull = GPIO_NOPULL;
    g.Pin  = PMIC_IRQ_PIN;
    HAL_GPIO_Init(PMIC_IRQ_PORT, &g);
    HAL_NVIC_SetPriority(PMIC_IRQ_EXTI_IRQn, 11, 0);
    HAL_NVIC_EnableIRQ(PMIC_IRQ_EXTI_IRQn);
#else
    /* 3.3 V enable: HIGH before anything touches the PMIC.               */
    HAL_GPIO_WritePin(PWR_3V3_EN_PORT, PWR_3V3_EN_PIN, GPIO_PIN_SET);
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    g.Pin   = PWR_3V3_EN_PIN;
    HAL_GPIO_Init(PWR_3V3_EN_PORT, &g);
#endif
    rtc_init();
    s_rail_on = true;                           /* BUCK2 default-on (VSET2) */

    park_unused_pins();
    eink_set_power_hook(panel_power);           /* 2.8.0: PWM lease, stats */

    /* Stop 2 current: ultra-low-power BOR/PVD sampling, flash off in Stop. */
    HAL_PWREx_EnableUltraLowPowerMode();
    /* v2.4.1: flash is NOT powered down in Sleep (WFI) any more. With it
     * on, every interrupt woke the flash and immediately fetched its
     * vector from it; during the e-ink refresh's current peak that fetch
     * returned garbage (HardFault, PC 0x00930010, LR = EXC_RETURN, every
     * time ~817 ms into the splash refresh). Stop 2 still turns the flash
     * off on its own.                                                    */
    __HAL_FLASH_SLEEP_POWERDOWN_DISABLE();

    s_last_activity = HAL_GetTick();
}

/* ---- activity / policy --------------------------------------------------------- */

void power_note_activity(void) { s_last_activity = HAL_GetTick(); }

static bool sleep_blocked(void)
{
    /* Always on while music plays or the host owns the device.           */
    return player_state() == PLAYER_PLAYING || usb_app_active() ||
           buttons_any_pressed() ||
           library_state() == LIB_BUILDING || library_state() == LIB_SCANNING ||
           library_busy();                      /* 2.9.0: art pass        */
}

static bool s_sleep_req;
void power_request_sleep(void) { s_sleep_req = true; }

void power_panel_service(void)
{
    if (!eink_wants_rail_cycle()) return;
    if (player_state() == PLAYER_PLAYING || usb_app_active()) return;
    diag_step(STEP_SLEEP);
    uint32_t card_id = sdcard_card_id();
    player_prepare_sleep();                     /* files closed, paused    */
    settings_flush();
    settings_unmount();
    sdcard_power_off();                         /* pins hi-Z before the rail drops */
    eink_power_off();                           /* OE low, A side low      */
    power_rail_3v3(false);
    HAL_Delay(PWR_3V3_RECOVER_OFF_MS);
    power_rail_3v3(true);
    eink_power_on();
    eink_rail_cycled();
    bool same_card = false;
    if (settings_card_start()) {
        uint32_t id = sdcard_card_id();
        same_card = (id != 0 && id == card_id);
        if (same_card) settings_remount_quiet();
        else           settings_mount();
    }
    player_after_wake(same_card);
    ui_after_wake();
}

void power_poll(void)
{
    if (sleep_blocked()) { s_last_activity = HAL_GetTick(); s_sleep_req = false; return; }
    if (s_sleep_req) {
        s_sleep_req = false;
        power_sleep_now();
        return;
    }

    uint32_t timeout = power_timeout_ms(settings_get()->sleep_timeout);
    if (!timeout) return;                       /* "never"                 */
    if (HAL_GetTick() - s_last_activity >= timeout)
        power_sleep_now();
}

/* ---- Stop 2 helpers ---------------------------------------------------------------- */

#if BOARD_PC3_PMIC_IRQ
/* VBUS plug-in is the only PMIC event allowed to wake the system; removal
 * is masked while asleep and re-enabled on wake. Returns true if a plug-in
 * was latched (happened during sleep entry) - the caller wakes at once.  */
static bool vbus_wake_arm(bool sleeping)
{
    npm1300_vbus_irq_enable(true, !sleeping);
    uint8_t ev = npm1300_take_vbus_events();    /* drop the line, re-arm   */
    __HAL_GPIO_EXTI_CLEAR_IT(PMIC_IRQ_PIN);
    g_pmic_irq_pending = false;
    return sleeping && (ev & NPM_EV_VBUS_DETECTED);
}
#else
static bool vbus_wake_arm(bool sleeping)
{
    if (!s_rtc_ok) return false;
    if (sleeping) {
        /* LSI/16 = 2 kHz ticks -> PWR_VBUS_POLL_MS poll period. Each poll
         * is a Stop-2 exit on HSI16 plus a 2-byte I2C read (~0.1 ms).    */
        HAL_RTCEx_SetWakeUpTimer_IT(&s_rtc, (2000u * PWR_VBUS_POLL_MS) / 1000u - 1u,
                                    RTC_WAKEUPCLOCK_RTCCLK_DIV16, 0);
    } else {
        HAL_RTCEx_DeactivateWakeUpTimer(&s_rtc);
    }
    return false;
}
#endif

void RTC_IRQHandler(void)
{
    HAL_RTCEx_WakeUpTimerIRQHandler(&s_rtc);
}

void HAL_RTCEx_WakeUpTimerEventCallback(RTC_HandleTypeDef *hrtc)
{
    (void)hrtc;
    g_pwr_wake_flags |= PWR_WAKE_RTC;
}

/* Enter Stop 2 once; returns with SYSCLK = HSI16 and SysTick running.
 * Called with interrupts masked (PRIMASK): WFI still wakes on a pending
 * IRQ, so a flag raised just before entry cannot be lost.               */
static void stop2_once(void)
{
    HAL_SuspendTick();
    __HAL_PWR_CLEAR_FLAG(PWR_FLAG_STOPF);
    HAL_PWREx_EnterSTOP2Mode(PWR_STOPENTRY_WFI);
    /* -- asleep -- */
    SystemCoreClockUpdate();                    /* HSI16 after wake-up     */
    HAL_InitTick(TICK_INT_PRIORITY);
    HAL_ResumeTick();
}

/* Sleep until a qualifying wake source fires. Returns true if the wake
 * was a power-input (VBUS) plug-in.                                      */
static bool stop2_until_wake(void)
{
    bool vbus_was = npm1300_vbus_status() != NPM_VBUS_NONE;

    for (;;) {
        __disable_irq();
        if (!g_pwr_wake_flags) stop2_once();
        __enable_irq();                         /* ISRs run here           */

        uint32_t f;
        __disable_irq();
        f = g_pwr_wake_flags;
        g_pwr_wake_flags = 0;
        __enable_irq();

        if (f & PWR_WAKE_FORCE)  return (f & PWR_WAKE_PMIC) != 0;
        if (f & PWR_WAKE_BUTTON) return false;

        if (f & PWR_WAKE_CODEC) {
            /* Only a headphone PLUG wakes (unplug is masked while asleep,
             * but re-check the status in case both latched).              */
            if (cs43131_service_irq_event() == CS_HP_EVENT_PLUG) return false;
        }

#if BOARD_PC3_PMIC_IRQ
        if (f & PWR_WAKE_PMIC) {
            /* PMIC asserted GPIO0: read + clear (drops the line).         */
            g_pmic_irq_pending = false;
            uint8_t ev = npm1300_take_vbus_events();
            if (ev & NPM_EV_VBUS_DETECTED) return true;   /* power input */
        }
        (void)vbus_was;
#else
        if (f & PWR_WAKE_RTC) {
            bool vbus = npm1300_vbus_status() != NPM_VBUS_NONE;
            bool plugged = vbus && !vbus_was;
            vbus_was = vbus;
            if (plugged) return true;           /* power input appeared    */
        }
#endif
    }
}

/* ======================================================================== *
 * 2.8.0-powerlab (powerlab.h): PWM lease, HSI48 on demand, two clock
 * speeds, codec standby, sleep in waits, light sleep between key presses.
 * Every mechanism can be switched off on the lab page; off = 2.7.1.
 * ======================================================================== */

void pl_note_lsleep(uint32_t ms);              /* powerlab.c               */
void port_timer_retime(void);                  /* esp_compat.c             */

/* ---- BUCK1 forced-PWM lease ------------------------------------------- *
 * 2.7.1 kept BUCK1 (the 1.8 V MCU + codec rail) in forced PWM the whole
 * time the player was awake: BOR sits only ~100 mV below 1.8 V and load
 * steps must not dip the rail. The nPM1300 switches to PWM by itself above
 * ~90 mA (auto mode); below that it runs hysteretic with ~50 mV ripple.
 * The lease forces PWM only around the load steps: panel boosters, codec
 * power-up, clock switches, USB - and, unless "PWM off in playback" is on,
 * the whole time audio is playing. Turning PWM ON happens before the load
 * step, synchronously; turning it OFF waits 50 ms in power_service().    */
static uint32_t s_pwm_votes;
static bool     s_pwm_on = true;
static uint32_t s_pwm_off_t;
static uint32_t s_codec_start_t;               /* PWMV_CODEC: timed hold   */

static void pwm_apply(bool on)
{
    if (on == s_pwm_on) return;
    uint32_t step = g_diag_step;
    diag_step(STEP_PL_PWM);
    bool ok = npm1300_buck1_pwm(on);
    g_diag_step = step;
    pl_stats_t *st = pl_stats();
    if (!ok) {
        st->pwm_fails++;
        pl_event(PLE_PWM_FAIL, on);
        return;
    }
    s_pwm_on = on;
    st->pwm_switches++;
    pl_acc_pwm(on);
    pl_event(on ? PLE_PWM_ON : PLE_PWM_OFF, (uint16_t)s_pwm_votes);
}

static bool pwm_wanted(void)
{
    if (!pl_on(PL_PWM_LEASE)) return true;             /* 2.7.1: always    */
    uint32_t v = s_pwm_votes;
    if (pl_on(PL_PWM_LEAN)) v &= ~PWMV_AUDIO;
    return v != 0u;
}

void power_pwm_vote(uint32_t bit, bool on)
{
    bool had = (s_pwm_votes & bit) != 0u;
    if (on) s_pwm_votes |= bit;
    else    s_pwm_votes &= ~bit;
    if (on && pwm_wanted()) pwm_apply(true);          /* before the step  */
    if (!on && had) s_pwm_off_t = HAL_GetTick();      /* 50 ms grace      */
}

void power_pwm_init(void)
{
    s_pwm_on = false;
    pwm_apply(true);                                   /* boot: as 2.7.1   */
}

/* Panel boosters about to start / now off (eink_set_power_hook).          */
static void panel_power(bool analog)
{
    pl_acc_panel(analog);
    power_pwm_vote(PWMV_PANEL, analog);
}

/* ---- HSI48 on demand ---------------------------------------------------- *
 * HSI48 (with CRS) clocks the SDMMC kernel and USB. 2.7.1 left it running
 * always (~0.35 mA at VDD). Now every card access switches it on first
 * (sdcard_kernel_clock_request), USB keeps it on while its stack is up,
 * and power_service() turns it off 100 ms after the last card access.    */
static bool     s_hsi48_on = true;
static uint32_t s_hsi48_t;

void power_hsi48_use(void)
{
    s_hsi48_t = HAL_GetTick();
    if (RCC->CR & RCC_CR_HSI48RDY) {
        if (!s_hsi48_on) { s_hsi48_on = true; pl_acc_hsi48(true); }
        return;
    }
    uint32_t step = g_diag_step;
    diag_step(STEP_PL_HSI48);
    SET_BIT(RCC->CR, RCC_CR_HSI48ON);
    uint32_t guard = 0;
    while (!(RCC->CR & RCC_CR_HSI48RDY) && ++guard < 200000u) { }
    g_diag_step = step;
    pl_stats_t *st = pl_stats();
    if (!(RCC->CR & RCC_CR_HSI48RDY)) {
        st->hsi48_fails++;
        pl_event(PLE_HSI48_FAIL, 0);
        return;
    }
    st->hsi48_starts++;
    if (!s_hsi48_on) { s_hsi48_on = true; pl_acc_hsi48(true); }
}

void sdcard_kernel_clock_request(void) { power_hsi48_use(); }

static bool usb_stack_up(void)
{
    usb_state_t u = usb_app_state();
    return u == USB_MSC;
}

static void hsi48_off(void)
{
    if (!(RCC->CR & RCC_CR_HSI48ON)) { s_hsi48_on = false; return; }
    uint32_t step = g_diag_step;
    diag_step(STEP_PL_HSI48);
    CLEAR_BIT(RCC->CR, RCC_CR_HSI48ON);
    g_diag_step = step;
    s_hsi48_on = false;
    pl_acc_hsi48(false);
    pl_event(PLE_HSI48_OFF, 0);
}

static void hsi48_service(uint32_t now)
{
    if (!pl_on(PL_HSI48_GATE) || usb_stack_up()) {
        if (!(RCC->CR & RCC_CR_HSI48RDY)) power_hsi48_use();
        s_hsi48_t = now;
        return;
    }
    if ((RCC->CR & RCC_CR_HSI48ON) && now - s_hsi48_t >= 100u) hsi48_off();
}

/* ---- two clock speeds ----------------------------------------------------- */
static uint32_t s_cruise_since;                /* boost not needed since   */
static uint32_t s_clk_fail_t;
static bool     s_clk_failed;

static void clock_switch(clk_mode_t m)
{
    bool ahb = settings_get()->pl_cruise != 0;
    uint32_t step = g_diag_step;
    diag_step(STEP_PL_CLOCK);
    power_pwm_vote(PWMV_CLOCK, true);
    bool ok = clk_set(m, ahb);
    power_pwm_vote(PWMV_CLOCK, false);
    g_diag_step = step;
    pl_stats_t *st = pl_stats();
    st->clk_switches++;
    pl_acc_boost(clk_mode() == CLK_BOOST);
    if (!ok) {
        /* clk_set() fell back to 160 MHz. Cruise stays off until it is
         * switched on again on the lab page.                              */
        st->clk_fails++;
        s_clk_failed = true;
        s_clk_fail_t = HAL_GetTick();
        pl_event(PLE_CLK_FAIL, (uint16_t)m);
        pl_quarantine(PL_CLK_CRUISE);
        return;
    }
    pl_event(m == CLK_BOOST ? PLE_CLK_BOOST : PLE_CLK_CRUISE, ahb);
}

static bool boost_needed(void)
{
    if (!pl_on(PL_CLK_CRUISE)) return true;
    usb_state_t u = usb_app_state();
    if (u == USB_MSC || u == USB_PROMPT) return true;
    lib_state_t ls = library_state();
    if (ls == LIB_BUILDING || ls == LIB_SCANNING || library_busy()) return true;
    /* 2.9.0: the grayscale planner walks 40,000 pixels per scan pair.    */
    if (eink_gray_active() && eink_settling()) return true;
    return player_needs_boost();
}

void power_boost_now(void)
{
    if (clk_mode() == CLK_BOOST || eink_settling()) return;
    s_cruise_since = HAL_GetTick();
    clock_switch(CLK_BOOST);
}

static void clock_service(uint32_t now)
{
    if (boost_needed()) {
        s_cruise_since = now;
        if (clk_mode() != CLK_BOOST) clock_switch(CLK_BOOST);
        return;
    }
    /* A refused switch is not retried for a minute (the log says why).    */
    if (s_clk_failed && now - s_clk_fail_t < 60000u) return;
    s_clk_failed = false;
    if (now - s_cruise_since < 300u) return;           /* hysteresis       */
    static uint8_t s_variant = 0xFF;
    uint8_t v = settings_get()->pl_cruise;
    if (clk_mode() != CLK_CRUISE || v != s_variant) {
        s_variant = v;
        clock_switch(CLK_CRUISE);
    }
}

/* ---- codec standby -------------------------------------------------------- */
static uint32_t s_out_idle_since;
static bool     s_stby_ours;                   /* standby is our doing     */

bool power_audio_clocks_ensure(void)
{
    s_codec_start_t = HAL_GetTick();
    power_pwm_vote(PWMV_CODEC, true);                  /* HP power-up next */
    if (cs43131_clocks_on()) return true;
    uint32_t step = g_diag_step;
    diag_step(STEP_PL_CODEC_WAKE);
    bool ok = cs43131_wake();
    sai_clock_pin(true);
    g_diag_step = step;
    s_out_idle_since = HAL_GetTick();
    pl_event(PLE_CODEC_WAKE, ok);
    if (!ok) {
        /* The crystal did not come back from standby: one more try, and
         * standby stays off from now on.                                  */
        pl_stats()->codec_fails++;
        pl_event(PLE_CODEC_FAIL, 0);
        pl_quarantine(PL_CODEC_STBY);
        ok = cs43131_wake();
        sai_clock_pin(true);
    }
    return ok;
}

static void codec_service(uint32_t now)
{
    if (s_pwm_votes & PWMV_CODEC && now - s_codec_start_t >= 500u)
        power_pwm_vote(PWMV_CODEC, false);
    bool running = pipe_mode() != PIPE_IDLE;
    power_pwm_vote(PWMV_AUDIO, pipe_mode() != PIPE_IDLE);
    if (running) { s_out_idle_since = now; return; }
    if (cs43131_clocks_on()) s_stby_ours = false;
    if (!pl_on(PL_CODEC_STBY)) {
        /* Switched off (or quarantined) while in our standby: 2.7.1 kept
         * the crystal running, so bring it back.                          */
        if (s_stby_ours) { s_stby_ours = false; (void)power_audio_clocks_ensure(); }
        return;
    }
    if (cs43131_clocks_on() && now - s_out_idle_since >= 2000u) {
        s_stby_ours = true;
        uint32_t step = g_diag_step;
        diag_step(STEP_PL_CODEC_STBY);
        (void)cs43131_standby();
        sai_clock_pin(false);                          /* CLKOUT stopped   */
        g_diag_step = step;
        pl_stats()->codec_stby_n++;
        pl_event(PLE_CODEC_STBY, 0);
    }
}

/* ---- sleep in waits --------------------------------------------------------- */
bool port_idle_wfi(void) { return pl_on(PL_WFI_WAITS); }

/* HAL_Delay (weak in the HAL): the same wait, asleep between SysTicks.   */
void HAL_Delay(uint32_t Delay)
{
    uint32_t t0 = HAL_GetTick();
    uint32_t wait = Delay;
    if (wait < HAL_MAX_DELAY) wait += (uint32_t)uwTickFreq;
    while ((HAL_GetTick() - t0) < wait) port_wfi_if_allowed();
}

/* Panel DMA (ssd1681_port_stm32.c weak hooks).                             */
bool ssd1681_port_dma_allowed(void) { return pl_on(PL_EINK_DMA); }
void ssd1681_port_dma_report(bool ok)
{
    pl_stats_t *st = pl_stats();
    st->dma_xfers++;
    if (!ok) { st->dma_fails++; pl_event(PLE_DMA_FAIL, 0); pl_quarantine(PL_EINK_DMA); }
}

/* An SD transfer failed (diskio_sd.c). With HSI48 gating on, the gating
 * is the first suspect: it is quarantined and HSI48 stays on.             */
void power_sd_error(void)
{
    if (!pl_on(PL_HSI48_GATE)) return;
    pl_event(PLE_HSI48_FAIL, 1);
    pl_quarantine(PL_HSI48_GATE);
    power_hsi48_use();
}

/* ---- light sleep (Stop 2 between key presses) ------------------------------- *
 * Conditions: nothing playing and the DAC/SAI already off, no USB data
 * mode or prompt, no library work, no key activity (raw or debounced, no
 * double-press window), the panel settled with its boosters off, no
 * pending codec/PMIC/card event. Then: Stop 2 with the picture left on
 * the panel, the 3.3 V rail, SD card (clock stopped) and codec detect up.
 * Wake: any key, headphone plug/unplug, VBUS, card detect, or the RTC
 * heartbeat (lab setting, default 1 s) that lets timers, settings saves,
 * the battery poll and the deep-sleep timeout run on time. On wake the
 * SysTick time is advanced by the RTC-measured sleep, so every HAL_GetTick
 * timer stays right, and the clock speed from before is restored.        */
static uint32_t s_btn_wake_t;

static bool lsleep_ok(uint32_t now)
{
    if (!pl_on(PL_LSLEEP) || !s_rtc_ok) return false;
    if (player_state() == PLAYER_PLAYING || pipe_mode() != PIPE_IDLE) return false;
    if (usb_app_state() == USB_MSC ||
        usb_app_state() == USB_PROMPT) return false;
    lib_state_t ls = library_state();
    if (ls == LIB_BUILDING || ls == LIB_SCANNING || library_busy()) return false;
    if (now - s_btn_wake_t < 150u) return false;       /* let debounce run */
    if (!buttons_idle() || buttons_reboot_request()) return false;
    if (eink_settling() || eink_analog_on()) return false;
    if (s_sleep_req || g_codec_irq_pending || g_pmic_irq_pending || g_sd_cd_changed)
        return false;
    if (s_pwm_votes & PWMV_CODEC) return false;
    return true;
}

static void lsleep_once(void)
{
    uint32_t step = g_diag_step;
    diag_step(STEP_PL_LSLEEP);
    uint32_t tick = pl_lsleep_tick_ms();
    if (s_pwm_on) pwm_apply(false);                    /* auto mode asleep */
    if (s_hsi48_on && pl_on(PL_HSI48_GATE)) hsi48_off();
    if (HAL_RTCEx_SetWakeUpTimer_IT(&s_rtc, tick * 2u - 1u, RTC_WAKEUPCLOCK_RTCCLK_DIV16, 0)
        != HAL_OK) {
        /* No heartbeat, no light sleep: timers would stop with SysTick.  */
        s_rtc_ok = false;
        pl_event(PLE_RTC_FAIL, 0);
        pl_quarantine(PL_LSLEEP);
        g_diag_step = step;
        return;
    }
    pl_event(PLE_LS_ENTER, (uint16_t)tick);
    uint32_t t0 = rtc_ms();

    /* Flags left from awake time are stale here; anything that arrives
     * from now on wakes (a pending interrupt ends the WFI even with
     * PRIMASK set) or, if it came after lsleep_ok(), aborts.              */
    __disable_irq();
    g_pwr_wake_flags = 0;
    bool abort = g_codec_irq_pending || g_pmic_irq_pending || g_sd_cd_changed ||
                 !buttons_idle();
    if (!abort) {
        diag_step(STEP_PL_STOP2);
        HAL_SuspendTick();
        __HAL_PWR_CLEAR_FLAG(PWR_FLAG_STOPF);
        HAL_PWREx_EnterSTOP2Mode(PWR_STOPENTRY_WFI);
        /* -- asleep: wakes on HSI16 -- */
        SystemCoreClockUpdate();
        HAL_InitTick(TICK_INT_PRIORITY);
        HAL_ResumeTick();
    }
    __enable_irq();                                    /* ISRs run here    */

    diag_step(STEP_PL_WAKE);
    uint32_t slept = rtc_elapsed(t0, rtc_ms());
    if (slept > 40000u || abort) slept = 0;            /* implausible      */
    __disable_irq();
    uwTick += slept;                                   /* timers stay right */
    __enable_irq();
    (void)HAL_RTCEx_DeactivateWakeUpTimer(&s_rtc);
    if (!abort && !clk_restore_after_stop()) {
        pl_stats()->clk_fails++;
        pl_event(PLE_CLK_FAIL, 0xFF);
    }

    uint32_t f = g_pwr_wake_flags;
    pl_stats_t *st = pl_stats();
    uint16_t src = 0;
    if (f & PWR_WAKE_BUTTON) { st->wake_btn++;   src |= 1u; s_btn_wake_t = HAL_GetTick(); }
    if (f & PWR_WAKE_CODEC)  { st->wake_codec++; src |= 2u; }
    if (f & PWR_WAKE_PMIC)   { st->wake_pmic++;  src |= 4u; }
    if (f & PWR_WAKE_RTC)    { st->wake_rtc++;   src |= 8u; }
    if (g_sd_cd_changed)     { st->wake_sdcd++;  src |= 16u; }
    if (!src && !abort)      { st->wake_other++; pl_event(PLE_LS_NOSRC, 0); }
    __disable_irq();
    g_pwr_wake_flags &= ~(PWR_WAKE_RTC | PWR_WAKE_BUTTON | PWR_WAKE_CODEC | PWR_WAKE_PMIC);
    __enable_irq();
    if (!abort) pl_note_lsleep(slept);
    pl_event(PLE_LS_EXIT, src);
    g_diag_step = step;
}

void power_idle(void)
{
    if (lsleep_ok(HAL_GetTick())) lsleep_once();
    else __WFI();
}

/* Main loop, step 5 (never from the e-ink idle hook).                       */
void power_service(void)
{
    uint32_t now = HAL_GetTick();
    pl_context(clk_mode() == CLK_CRUISE, (uint8_t)usb_app_state(), (uint8_t)player_state());
    eink_set_short_tail(pl_on(PL_SHORT_TAIL));
    power_pwm_vote(PWMV_USB, usb_stack_up());
    codec_service(now);
    clock_service(now);
    hsi48_service(now);
    if (s_pwm_on && !pwm_wanted() && now - s_pwm_off_t >= 50u) pwm_apply(false);
    else if (!s_pwm_on && pwm_wanted()) pwm_apply(true);
}

/* ---- the sleep cycle -------------------------------------------------------------- */

static void wake_flag_set(uint32_t f)          /* ISRs also write the word */
{
    __disable_irq();
    g_pwr_wake_flags |= f;
    __enable_irq();
}

void power_sleep_now(void)
{
    /* 0. Flags left over from normal operation (every key press and codec
     *    IRQ sets one) must not cut the sleep short - but anything that
     *    happens from here on must wake us (v2.2 cleared them only just
     *    before Stop 2 and lost events from the ~2 s sleep entry).       */
    diag_step(STEP_SLEEP);
    __disable_irq();
    g_pwr_wake_flags = 0;
    __enable_irq();
    bool vbus_before = npm1300_vbus_status() != NPM_VBUS_NONE;
    uint32_t card_id = sdcard_card_id();

    /* 1. state -> SD while SD is still powered.                           */
    player_prepare_sleep();
    usb_app_prepare_sleep();
    settings_flush();
    fuelgauge_before_sleep();

    /* 2. completely white screen, then the panel is powered down.         */
    ui_prepare_sleep();
    eink_power_off();

    /* 3. storage idle. 2.6.7: the card stays powered (rail on), bus
     * stopped - see sdcard_idle().                                       */
    settings_unmount();
    sdcard_idle();

    /* 4. codec to standby, only "headphones plugged" may interrupt.        */
    if (cs43131_sleep() == CS_HP_EVENT_PLUG)
        wake_flag_set(PWR_WAKE_FORCE);          /* plugged during entry    */
    sai_clock_pin(false);                       /* CLKOUT stopped          */

    /* 5. 2.6.7: the +3.3 V rail (BUCK2) stays ON through sleep. It feeds
     * the SD card, the TXS02612 card side, the panel (deep sleep, ~1 uA)
     * and VDDUSB; switching it off left the card without a clean power-on
     * reset after long sleeps (see CHANGELOG 2.6.6/2.6.7). Costs the
     * card's standby current. VDDUSB is still isolated inside the MCU.  */
    HAL_PWREx_DisableVddUSB();
    HAL_NVIC_DisableIRQ(SD_CD_EXTI_IRQn);       /* card swap is no wake    */

    pwm_apply(false);                           /* auto mode: low Iq        */
    pl_event(PLE_DEEP_SLEEP, 0);

    /* 6. Stop 2 until a real wake source.                                  */
    if (vbus_wake_arm(true) ||
        (!vbus_before && npm1300_vbus_status() != NPM_VBUS_NONE))
        wake_flag_set(PWR_WAKE_FORCE | PWR_WAKE_PMIC);
    bool woke_by_vbus = stop2_until_wake();
    vbus_wake_arm(false);

    /* ---- wake ---------------------------------------------------------------- */
    SystemClock_Config();                       /* back to 160 MHz         */
    clk_note_boost();                           /* 2.8.0: boost after wake */
    port_timer_retime();
    pl_acc_boost(true);
    power_hsi48_use();                          /* SystemClock_Config: on  */
    diag_step(STEP_WAKE);
    pl_event(PLE_DEEP_WAKE, 0);
    buttons_ignore_until_release();             /* swallow the wake press  */
    pwm_apply(true);
    fuelgauge_after_wake();

    /* Rail never went off (2.6.7). Screen first: everything it shows (menu, tags, art, position) is
     * still in RAM, so the user sees the previous state ~0.3 s after the
     * press, while storage and audio come back behind it.                */
    eink_power_on();                            /* panel known white       */
    ui_after_wake();                            /* partial redraw          */

    cs43131_wake();
    sai_clock_pin(true);
    if (woke_by_vbus) usb_app_vbus_replugged();

    __HAL_GPIO_EXTI_CLEAR_IT(SD_CD_PIN);
    HAL_NVIC_EnableIRQ(SD_CD_EXTI_IRQn);
    bool same_card = false;
    if (settings_card_start()) {
        uint32_t id = sdcard_card_id();
        same_card = (id != 0 && id == card_id);
        if (same_card) settings_remount_quiet();
        else           settings_mount();        /* new card: full reload   */
    }
    player_after_wake(same_card);               /* re-open track, paused   */

    s_last_activity = HAL_GetTick();
}
