/**
 * @file    eink.h
 * @brief   SSD1681 driver for the WeAct 1.54" 200x200 e-paper module.
 *
 * Refresh strategy (tuned for e-ink, per software configuration.txt):
 *   - eink_refresh_full():          slow (~2 s), the panel's OTP B/W
 *     waveform. Grays are dithered in software (gfx.c).
 *   - eink_refresh_partial():       fast (~300 ms), no flash, B/W only,
 *     whole panel - used for screen-local changes (menu cursor).
 *   - eink_refresh_partial_area():  windowed partial - only the touched
 *     rows/columns are re-driven. This is what makes the 1-px battery
 *     and progress-bar "threshold ticks" essentially free: nothing else
 *     on the panel is exercised, so no new ghosting elsewhere.
 *   - The UI decides when accumulated partials warrant a full clean
 *     (user-tunable "Anim speed" / ghosting-tolerance setting).
 *
 * Framebuffer: 1 bpp (plane BW, 1 = black). A second plane (GY) still
 * exists for gfx_get_pixel() but stays empty: 2.5.0 is B/W + dithering.
 *
 * All drawing happens in RAM (2 x 5000 bytes); the driver only moves the
 * planes into the panel and triggers a waveform.
 */
#ifndef EINK_H
#define EINK_H

#include <stdbool.h>
#include <stdint.h>

#define EINK_FB_SIZE   (200u * 200u / 8u)

void eink_init(void);                       /* power-up + full init        */
void eink_sleep(void);                      /* deep sleep (retains image)  */
void eink_wake(void);                       /* re-init after deep sleep    */

/* System sleep (V2 switched 3.3 V rail):
 *   eink_power_off(): panel deep sleep, TXB0106 OE low, MCU-side pins
 *                     driven low / hi-Z - call while the rail is still on
 *                     and AFTER the screen has been refreshed to white.
 *   eink_power_on():  after the rail is back: OE high, reset + init, and
 *                     the controller's "previous image" RAM is seeded
 *                     all-white, because the panel is known to be white.
 *                     The next eink_refresh_partial() therefore paints the
 *                     new screen straight from white - no full flash.     */
void eink_power_off(void);
void eink_power_on(void);

uint8_t *eink_framebuffer(void);            /* BW plane, 1 = dark          */
uint8_t *eink_framebuffer_gray(void);       /* GY plane, 1 = gray detail   */

void eink_refresh_full(void);               /* full waveform, blocking     */
void eink_refresh_partial(void);            /* partial, whole panel        */
/* 2.6.3, menus: partial + a reinforcing pass that drives every pixel
 * once more towards its own colour - clears ghosting without a flash.   */
void eink_refresh_partial_clean(void);
/* 2.6.3: full refresh on the OTP's hot-weather waveform (temperature
 * register forced to 100 C) - shorter, fewer flashes. Warm panels only. */
void eink_refresh_full_fast(void);
/* Windowed partial: x/w are rounded out to byte (8-px) boundaries.        */
void eink_refresh_partial_area(int x, int y, int w, int h);
bool eink_busy(void);                       /* panel BUSY pin              */

/* Called repeatedly while a refresh waits on BUSY (0.3-4 s). The app
 * hooks the audio decode pump + USB servicing here, so a refresh never
 * starves the 186 ms audio ring. Must not draw or refresh the panel.     */
void eink_set_idle_hook(void (*hook)(void));
bool eink_is_asleep(void);                  /* controller in deep sleep    */
/* Call every main-loop lap: turns the panel boosters off once partial
 * refreshes have stopped for a moment (they stay on during a burst).     */
void eink_service(void);

/* "Contrast" UI setting (0..4): biases the drive voltage / VCOM to trade
 * darkness against ghosting. 2 = factory OTP values. */
void eink_set_contrast(uint8_t level);

#endif /* EINK_H */
