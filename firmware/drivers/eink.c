/**
 * @file    eink.c
 * @brief   SSD1681 (1.54" 200x200) driver - 4-wire SPI through TXB0106.
 *
 * Electrical notes:
 *   - SPI1 @ <= 10 MHz, mode 0, MSB first, write-only (SDIO pin is MOSI).
 *   - V2: the TXB0106's OE is driven by PA3 (330k pull-down = disabled by
 *     default) and the panel runs from the switched +3.3 V rail. OE is
 *     raised only while the rail is up; before the rail drops the panel is
 *     put in deep sleep, OE lowered and the A-side pins driven low.
 *   - RES# is held low from reset (board pull) until eink_init() runs.
 *
 * Command set per SSD1681 datasheet / WeAct reference code.
 *
 * 2.5.0: black and white only. Grays are dithered by gfx.c; every
 * refresh runs one of the panel's factory (OTP) waveforms - full (mode 1)
 * or partial (mode 2). The experimental register-loaded 4-gray LUT is
 * gone.
 *
 * 2.5.1-2.6.0 tried a register-loaded partial waveform; it hung the
 * player in USB modes and was removed in 2.6.3 - only OTP waveforms are
 * used.
 *
 * 2.6.3 adds two gentler refreshes for menus (see eink.h):
 *   - eink_refresh_partial_clean(): a normal partial, then a second
 *     "reinforcing" partial with the RED (old) RAM set to the INVERSE of
 *     the new image. Every pixel then counts as changed, so each one is
 *     driven once more straight towards its own colour - black further
 *     black, white further white - which clears most of the ghost left by
 *     the previous screen without the black/white flash of a full
 *     refresh. Costs one extra partial (~0.3-0.5 s).
 *   - eink_refresh_full_fast(): a full refresh with the controller's
 *     temperature register forced to 100 C (0x1A), so it loads the OTP's
 *     hot-weather mode-1 waveform - shorter, with fewer black/white
 *     swings (the "fast refresh" of the Good Display / Waveshare demo code
 *     for this panel). The real temperature is re-read by the next
 *     update's "load temperature" step, so partials are unaffected. Under-
 *     drives a cold panel: the caller only uses it when it's warm.
 *
 * Partial refreshes keep the panel's analog supply (gate/source boosters)
 * on between updates - update control 0xFC instead of 0xFF - so a burst
 * of menu steps doesn't pay the booster start-up and shut-down on every
 * step (the "power up once" trick from InkBoy; 0xFC / 0x83 is the
 * sequence GxEPD2 uses on this SSD1681 panel). eink_service() switches
 * the supply off (0x83) once the panel has been idle for
 * EINK_ANALOG_IDLE_MS, and it is always switched off before deep sleep
 * or a rail power-down.
 */
#include "eink.h"
#include "board.h"
#include "diag.h"
#include "stm32u5xx_hal.h"

#include <string.h>

/* ---- SSD1681 commands ------------------------------------------------ */
#define CMD_DRIVER_OUTPUT       0x01
#define CMD_GATE_VOLTAGE        0x03
#define CMD_SOURCE_VOLTAGE      0x04
#define CMD_DEEP_SLEEP          0x10
#define CMD_DATA_ENTRY          0x11
#define CMD_SW_RESET            0x12
#define CMD_TEMP_SENSOR         0x18
#define CMD_MASTER_ACTIVATE     0x20
#define CMD_DISP_UPDATE_CTRL1   0x21
#define CMD_DISP_UPDATE_CTRL2   0x22
#define CMD_WRITE_RAM_BW        0x24
#define CMD_WRITE_RAM_RED       0x26    /* holds "previous" image for partial */
#define CMD_WRITE_TEMP          0x1A    /* temperature register (12-bit)    */
#define CMD_WRITE_VCOM          0x2C
#define CMD_WRITE_LUT           0x32
#define CMD_BORDER_WAVEFORM     0x3C
#define CMD_RAM_X_RANGE         0x44
#define CMD_RAM_Y_RANGE         0x45
#define CMD_RAM_X_ADDR          0x4E
#define CMD_RAM_Y_ADDR          0x4F

#define STRIDE  (EINK_WIDTH / 8)

static SPI_HandleTypeDef s_spi;
static uint8_t s_fb[EINK_FB_SIZE];          /* BW plane: 1 = dark half     */
static uint8_t s_gy[EINK_FB_SIZE];          /* GY plane: 1 = gray detail   */
/* B/W image currently on the glass. The partial waveform diffs the new
 * frame against the controller's RED RAM, which must therefore hold what
 * is SHOWN - not s_fb, which the UI has already overwritten with the next
 * frame by the time a refresh runs. (v1 re-seeded RED from s_fb after a
 * panel wake / 4-gray full, so the first partial afterwards diffed the new
 * frame against itself and nothing changed on screen.)                   */
static uint8_t s_shown[EINK_FB_SIZE];
static uint8_t s_contrast = 2;
static bool    s_asleep;
static bool    s_powered;                   /* rail up + OE high + inited  */
static bool    s_analog_on;                 /* boosters left on by 0xFC    */
static uint32_t s_analog_t;                 /* end of the last partial     */
#define EINK_ANALOG_IDLE_MS  1500u

static void  (*s_idle_hook)(void);
static bool    s_in_hook;

void eink_set_idle_hook(void (*hook)(void)) { s_idle_hook = hook; }

/* ---- low-level ------------------------------------------------------- */

static void cs(bool sel)  { HAL_GPIO_WritePin(EINK_CS_PORT, EINK_CS_PIN, sel ? GPIO_PIN_RESET : GPIO_PIN_SET); }
static void dc(bool data) { HAL_GPIO_WritePin(EINK_DC_PORT, EINK_DC_PIN, data ? GPIO_PIN_SET : GPIO_PIN_RESET); }

static void wr_cmd(uint8_t c)
{
    cs(true); dc(false);
    HAL_SPI_Transmit(&s_spi, &c, 1, 100);
    cs(false);
}

static void wr_data(const uint8_t *d, uint16_t n)
{
    cs(true); dc(true);
    HAL_SPI_Transmit(&s_spi, (uint8_t *)d, n, 1000);
    cs(false);
}

static void wr_cmd1(uint8_t c, uint8_t d) { wr_cmd(c); wr_data(&d, 1); }

bool eink_busy(void)
{
    return HAL_GPIO_ReadPin(EINK_BUSY_PORT, EINK_BUSY_PIN) == GPIO_PIN_SET;
}

static void wait_idle(uint32_t timeout_ms)
{
    uint32_t t0 = HAL_GetTick();
    while (eink_busy()) {
        if (HAL_GetTick() - t0 > timeout_ms) break;   /* fail soft: UI keeps working */
        /* v2.3: a refresh takes 0.3-4 s, longer than the audio ring lasts
         * (186 ms at 44.1 kHz). Keep the decoder and USB running here;
         * nap in WFI between polls (SysTick wakes us every 1 ms).        */
        if (s_idle_hook && !s_in_hook) {
            uint32_t step = g_diag_step;
            s_in_hook = true;
            s_idle_hook();
            s_in_hook = false;
            g_diag_step = step;
        }
        /* v2.4.1: no WFI here. The refresh is the board's biggest load
         * event; the CPU stays awake (no sleep/wake transitions, no flash
         * wake-ups) until BUSY drops. Costs ~1-2 s of CPU time per full
         * refresh, which is nothing next to the panel itself.           */
    }
}

/* Window in byte columns [xb0..xb1] and rows [y0..y1], inclusive.        */
static void set_window(uint8_t xb0, uint8_t xb1, uint8_t y0, uint8_t y1)
{
    wr_cmd1(CMD_DATA_ENTRY, 0x03);              /* X inc, Y inc            */
    wr_cmd(CMD_RAM_X_RANGE);
    uint8_t xr[2] = { xb0, xb1 };
    wr_data(xr, 2);
    wr_cmd(CMD_RAM_Y_RANGE);
    uint8_t yr[4] = { y0, 0x00, y1, 0x00 };
    wr_data(yr, 4);
    wr_cmd1(CMD_RAM_X_ADDR, xb0);
    wr_cmd(CMD_RAM_Y_ADDR);
    uint8_t ya[2] = { y0, 0x00 };
    wr_data(ya, 2);
}

static void set_window_full(void)
{
    set_window(0, STRIDE - 1, 0, EINK_HEIGHT - 1);
}

/* Push a rectangular region of a RAM plane.
 * SSD1681 expects 0 = black; our planes use 1 = dark, so invert.         */
static void push_plane_x(uint8_t ram_cmd, const uint8_t *plane, uint8_t xr,
                         uint8_t xb0, uint8_t xb1, uint8_t y0, uint8_t y1)
{
    set_window(xb0, xb1, y0, y1);
    wr_cmd(ram_cmd);
    cs(true); dc(true);
    uint8_t buf[STRIDE];
    for (int y = y0; y <= y1; y++) {
        int n = xb1 - xb0 + 1;
        const uint8_t *src = &plane[y * STRIDE + xb0];
        for (int i = 0; i < n; i++) buf[i] = (uint8_t)(src[i] ^ xr);
        HAL_SPI_Transmit(&s_spi, buf, (uint16_t)n, 1000);
    }
    cs(false);
}

static void push_plane(uint8_t ram_cmd, const uint8_t *plane,
                       uint8_t xb0, uint8_t xb1, uint8_t y0, uint8_t y1)
{
    push_plane_x(ram_cmd, plane, 0xFF, xb0, xb1, y0, y1);
}

static void push_fb(uint8_t ram_cmd)
{
    push_plane(ram_cmd, s_fb, 0, STRIDE - 1, 0, EINK_HEIGHT - 1);
}

/* Run one update sequence and wait for BUSY to drop.                     */
static void activate(uint8_t ctrl, uint32_t timeout_ms)
{
    wr_cmd1(CMD_DISP_UPDATE_CTRL2, ctrl);
    wr_cmd(CMD_MASTER_ACTIVATE);
    wait_idle(timeout_ms);
}

/* Boosters off (clock on, analog off, clock off) if a partial left them on. */
static void analog_off(void)
{
    if (!s_analog_on) return;
    activate(0x83, 200);
    s_analog_on = false;
}

static void hw_reset(void)
{
    HAL_GPIO_WritePin(EINK_RES_PORT, EINK_RES_PIN, GPIO_PIN_RESET);
    HAL_Delay(10);
    HAL_GPIO_WritePin(EINK_RES_PORT, EINK_RES_PIN, GPIO_PIN_SET);
    HAL_Delay(10);
    wait_idle(100);
    wr_cmd(CMD_SW_RESET);
    wait_idle(100);
}

/* Contrast levels other than 2 override VSH1/VSL/VCOM (see below).     */
static const struct { uint8_t vsh1, vsl, vcom; } k_contrast[5] = {
    { 0x2B, 0x28, 0x50 },   /* 0: light, least ghosting  (VSH1 10V)       */
    { 0x2F, 0x2D, 0x55 },   /* 1 */
    { 0x00, 0x00, 0x00 },   /* 2: factory / table defaults                */
    { 0x39, 0x32, 0x64 },   /* 3 */
    { 0x41, 0x3A, 0x70 },   /* 4: darkest                (VSH1 15V)       */
};

static void apply_contrast(void)
{
    /* Level 2 keeps factory OTP drive voltages. Other levels nudge the
     * source voltage / VCOM: darker blacks cost more ghosting and vice
     * versa. Values verified against the SSD1681 datasheet ranges.       */
    if (s_contrast == 2) return;
    const uint8_t src[3] = { k_contrast[s_contrast].vsh1, 0x8E, k_contrast[s_contrast].vsl };
    wr_cmd(CMD_SOURCE_VOLTAGE);
    wr_data(src, 3);
    wr_cmd1(CMD_WRITE_VCOM, k_contrast[s_contrast].vcom);
}

static void panel_init(void)
{
    uint32_t step = g_diag_step;
    diag_step(STEP_EINK_WAKE);
    hw_reset();
    s_analog_on = false;                        /* reset = boosters off    */

    wr_cmd(CMD_DRIVER_OUTPUT);                 /* 200 gate lines (0xC7=199) */
    const uint8_t drv[3] = { 0xC7, 0x00, 0x00 };
    wr_data(drv, 3);

    wr_cmd1(CMD_BORDER_WAVEFORM, 0x05);        /* border follows LUT1      */
    wr_cmd1(CMD_TEMP_SENSOR, 0x80);            /* internal temp sensor     */
    apply_contrast();
    set_window_full();
    wait_idle(100);
    s_asleep = false;
    g_diag_step = step;
}

/* ---- public ----------------------------------------------------------- */

/* MCU-side pin setup. active = SPI + control pins live, OE high.
 * inactive = everything driven low (OE low first), BUSY analog - the
 * TXB0106 B side is unpowered, so nothing may float or source current.  */
static void pins(bool active)
{
    GPIO_InitTypeDef g = { 0 };
    __HAL_RCC_GPIOA_CLK_ENABLE();

    if (!active) {
        HAL_GPIO_WritePin(EINK_OE_PORT, EINK_OE_PIN, GPIO_PIN_RESET);
        HAL_GPIO_WritePin(GPIOA, EINK_CS_PIN | EINK_DC_PIN | EINK_RES_PIN |
                                 EINK_SCK_PIN | EINK_MOSI_PIN, GPIO_PIN_RESET);
        g.Mode  = GPIO_MODE_OUTPUT_PP;
        g.Speed = GPIO_SPEED_FREQ_LOW;
        g.Pin   = EINK_CS_PIN | EINK_DC_PIN | EINK_RES_PIN |
                  EINK_SCK_PIN | EINK_MOSI_PIN;
        HAL_GPIO_Init(GPIOA, &g);
        g.Mode = GPIO_MODE_ANALOG;
        g.Pin  = EINK_BUSY_PIN;
        HAL_GPIO_Init(EINK_BUSY_PORT, &g);
        return;
    }

    /* Control pins: CS idle high, RES held low until panel_init().        */
    HAL_GPIO_WritePin(EINK_CS_PORT, EINK_CS_PIN, GPIO_PIN_SET);
    HAL_GPIO_WritePin(EINK_RES_PORT, EINK_RES_PIN, GPIO_PIN_RESET);
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    g.Pin   = EINK_CS_PIN | EINK_DC_PIN | EINK_RES_PIN | EINK_OE_PIN;
    HAL_GPIO_Init(GPIOA, &g);

    g.Mode = GPIO_MODE_INPUT;                   /* BUSY: polled            */
    g.Pull = GPIO_NOPULL;
    g.Pin  = EINK_BUSY_PIN;
    HAL_GPIO_Init(EINK_BUSY_PORT, &g);

    /* SPI pins */
    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_HIGH;
    g.Alternate = EINK_SPI_AF;
    g.Pin = EINK_SCK_PIN | EINK_MOSI_PIN;
    HAL_GPIO_Init(GPIOA, &g);

    /* Level shifter on last: all A-side inputs are now defined.          */
    HAL_GPIO_WritePin(EINK_OE_PORT, EINK_OE_PIN, GPIO_PIN_SET);
}

void eink_init(void)
{
    __HAL_RCC_SPI1_CLK_ENABLE();
    pins(true);

    /* SPI1 kernel clock = 160 MHz PCLK2; /16 = 10 MHz, inside SSD1681 spec */
    s_spi.Instance               = EINK_SPI;
    s_spi.Init.Mode              = SPI_MODE_MASTER;
    s_spi.Init.Direction         = SPI_DIRECTION_2LINES_TXONLY;
    s_spi.Init.DataSize          = SPI_DATASIZE_8BIT;
    s_spi.Init.CLKPolarity       = SPI_POLARITY_LOW;
    s_spi.Init.CLKPhase          = SPI_PHASE_1EDGE;
    s_spi.Init.NSS               = SPI_NSS_SOFT;
    s_spi.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_16;
    s_spi.Init.FirstBit          = SPI_FIRSTBIT_MSB;
    s_spi.Init.NSSPMode          = SPI_NSS_PULSE_DISABLE;
    HAL_SPI_Init(&s_spi);

    memset(s_fb, 0x00, sizeof s_fb);            /* start all white (fb 0)  */
    memset(s_gy, 0x00, sizeof s_gy);
    panel_init();
    s_powered = true;
}

uint8_t *eink_framebuffer(void)      { return s_fb; }
uint8_t *eink_framebuffer_gray(void) { return s_gy; }

void eink_refresh_full(void)
{
    if (!s_powered) return;
    diag_step(STEP_EINK_FULL);
    if (s_asleep) eink_wake();
    wr_cmd1(CMD_BORDER_WAVEFORM, 0x05);         /* border follows LUT1     */
    push_fb(CMD_WRITE_RAM_BW);
    push_fb(CMD_WRITE_RAM_RED);                 /* seed "old" image too    */
    diag_step(STEP_EINK_FULL_WAIT);
    activate(0xF7, 4000);                       /* full, OTP LUT; ends with
                                                   the boosters off        */
    s_analog_on = false;
    memcpy(s_shown, s_fb, sizeof s_shown);
}

/* Fast full (see the header). 0x91 = clock on, load the mode-1 LUT for
 * the temperature register's value, clock off; 0xC7 = clock + analog on,
 * display mode 1, analog + clock off (no temperature / LUT reload).
 * Sequence per the Good Display GDEY0154D67 fast-refresh demo.          */
#define EINK_FAST_TEMP_C  100u
void eink_refresh_full_fast(void)
{
    if (!s_powered) return;
    diag_step(STEP_EINK_FULL);
    if (s_asleep) eink_wake();
    analog_off();                               /* 0x91 stops the clock    */
    wr_cmd1(CMD_BORDER_WAVEFORM, 0x05);
    push_fb(CMD_WRITE_RAM_BW);
    push_fb(CMD_WRITE_RAM_RED);
    const uint8_t t[2] = { EINK_FAST_TEMP_C, 0x00 };   /* A[11:4] = deg C */
    wr_cmd(CMD_WRITE_TEMP);
    wr_data(t, 2);
    activate(0x91, 200);
    diag_step(STEP_EINK_FULL_WAIT);
    activate(0xC7, 4000);
    s_analog_on = false;
    memcpy(s_shown, s_fb, sizeof s_shown);
}

/* Hardware reset + init, then load BOTH controller RAMs with the image
 * that is on the glass. A HW reset wipes them, and the SSD1681 partial
 * waveform runs over the whole panel (the RAM window only limits writes),
 * so every pixel outside a windowed update must already match.           */
static void reinit_with_shown(void)
{
    panel_init();
    push_plane(CMD_WRITE_RAM_RED, s_shown, 0, STRIDE - 1, 0, EINK_HEIGHT - 1);
    push_plane(CMD_WRITE_RAM_BW,  s_shown, 0, STRIDE - 1, 0, EINK_HEIGHT - 1);
}

static void partial_common_pre(void)
{
    diag_step(STEP_EINK_PARTIAL);
    if (s_asleep) eink_wake();
    wr_cmd1(CMD_BORDER_WAVEFORM, 0x80);         /* freeze border           */
}

/* Partial (mode 2, OTP LUT) that leaves the boosters running: 0xFC =
 * clock + analog on, load temperature + mode-2 LUT, display.             */
static void partial_activate(void)
{
    diag_step(STEP_EINK_PART_WAIT);
    activate(0xFC, 2000);
    s_analog_on = true;
    s_analog_t  = HAL_GetTick();
}

void eink_refresh_partial(void)
{
    if (!s_powered) return;
    partial_common_pre();
    push_fb(CMD_WRITE_RAM_BW);
    partial_activate();
    /* Copy the new image into the RED plane so the controller diffs
     * against it on the next partial. */
    push_fb(CMD_WRITE_RAM_RED);
    memcpy(s_shown, s_fb, sizeof s_shown);
}

void eink_refresh_partial_clean(void)
{
    if (!s_powered) return;
    eink_refresh_partial();
    /* Reinforcing pass: BW RAM still holds the new image; RED = its
     * inverse (push_plane XORs with 0xFF to reach SSD1681 polarity, so
     * the raw frame buffer IS the inverse), then RED = new again.        */
    diag_step(STEP_EINK_PARTIAL);
    push_plane_x(CMD_WRITE_RAM_RED, s_fb, 0x00, 0, STRIDE - 1, 0, EINK_HEIGHT - 1);
    partial_activate();
    push_fb(CMD_WRITE_RAM_RED);
}

void eink_refresh_partial_area(int x, int y, int w, int h)
{
    if (!s_powered || w <= 0 || h <= 0) return;
    /* Clamp + round x out to byte columns (SSD1681 X window is 8-px).    */
    int x1 = x + w - 1, y1 = y + h - 1;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 >= (int)EINK_WIDTH)  x1 = (int)EINK_WIDTH - 1;
    if (y1 >= (int)EINK_HEIGHT) y1 = (int)EINK_HEIGHT - 1;
    uint8_t xb0 = (uint8_t)(x >> 3), xb1 = (uint8_t)(x1 >> 3);

    partial_common_pre();
    push_plane(CMD_WRITE_RAM_BW, s_fb, xb0, xb1,
               (uint8_t)y, (uint8_t)y1);
    partial_activate();
    push_plane(CMD_WRITE_RAM_RED, s_fb, xb0, xb1,
               (uint8_t)y, (uint8_t)y1);
    for (int r = y; r <= y1; r++)
        memcpy(&s_shown[r * STRIDE + xb0], &s_fb[r * STRIDE + xb0],
               (size_t)(xb1 - xb0 + 1));
}

void eink_service(void)
{
    if (s_powered && !s_asleep && s_analog_on &&
        HAL_GetTick() - s_analog_t >= EINK_ANALOG_IDLE_MS)
        analog_off();
}

void eink_sleep(void)
{
    if (s_asleep || !s_powered) return;
    analog_off();
    wr_cmd1(CMD_DEEP_SLEEP, 0x01);              /* retain RAM              */
    s_asleep = true;
}

void eink_wake(void)
{
    if (!s_asleep || !s_powered) return;
    reinit_with_shown();                        /* deep sleep needs full re-init */
}

bool eink_is_asleep(void) { return s_asleep; }

/* Fill a whole RAM plane with "white" (0xFF in SSD1681 polarity).       */
static void fill_ram_white(uint8_t ram_cmd)
{
    set_window_full();
    wr_cmd(ram_cmd);
    cs(true); dc(true);
    uint8_t row[STRIDE];
    memset(row, 0xFF, sizeof row);
    for (int y = 0; y < (int)EINK_HEIGHT; y++)
        HAL_SPI_Transmit(&s_spi, row, STRIDE, 100);
    cs(false);
}

void eink_power_off(void)
{
    if (!s_powered) return;
    if (!s_asleep) {
        analog_off();
        wr_cmd1(CMD_DEEP_SLEEP, 0x01);
    }
    HAL_SPI_DeInit(&s_spi);
    __HAL_RCC_SPI1_CLK_DISABLE();
    pins(false);
    s_asleep  = true;
    s_powered = false;
}

void eink_power_on(void)
{
    if (s_powered) return;
    __HAL_RCC_SPI1_CLK_ENABLE();
    pins(true);
    HAL_SPI_Init(&s_spi);
    panel_init();                   /* HW reset wipes the controller RAM   */
    /* The glass is white (power.c refreshed it white before sleeping):
     * tell the controller so - "previous" = white, and "current" = white
     * until the UI pushes the new frame and runs a partial refresh.       */
    fill_ram_white(CMD_WRITE_RAM_RED);
    fill_ram_white(CMD_WRITE_RAM_BW);
    memset(s_shown, 0x00, sizeof s_shown);      /* 0 = white in fb terms   */
    s_powered = true;
}

void eink_set_contrast(uint8_t level)
{
    s_contrast = (level > 4) ? 4 : level;
    if (!s_asleep) apply_contrast();
}
