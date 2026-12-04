/**
 * @file    eink.h
 * @brief   Panel front-end for the 1.54" 200x200 GDEY0154D67 (SSD1681).
 *
 * 2.7.0: the panel is driven by the InkBoy driver fork (drivers/ssd1681_fast,
 * drivers/inkboy) that the display-test firmware proved on this board. This
 * file keeps the player's old eink_* calls on top of it.
 *
 *   A screen change is a burst of ~20 ms scans that drive only the pixels
 *   that change, 8 pulses each (about 0.3 s to settle, no flash). The scans
 *   are delivered one per eink_service() call, so the main loop keeps
 *   running between them and a new frame can replace the target at any
 *   time. A session starts with one clean (flashing) refresh and is cleaned
 *   again by the driver's own limit of 2400 scans.
 *
 * 2.8.0: the factory (OTP) waveforms are removed; every refresh, including
 * the boot screen, USB modes and fault recovery, uses the register drive.
 *
 * Framebuffer: 1 bpp, SSD1681 native: 1 = white, MSB = leftmost pixel,
 * 25 bytes per row (changed in 2.7.0 from 1 = black, so the buffer can be
 * handed to the driver without a copy). gfx.c is the only writer.
 */
#ifndef EINK_H
#define EINK_H

#include <stdbool.h>
#include <stdint.h>

#define EINK_FB_SIZE   (200u * 200u / 8u)

void eink_init(void);                       /* timer, port, first power-on */
void eink_sleep(void);                      /* closes a device left without a
                                               session (the session stays)   */
void eink_wake(void);
bool eink_is_asleep(void);

/* System sleep. eink_power_off(): settle, deep sleep, TXB0106 OE low, pins
 * low. eink_power_on(): driver re-opened; the glass is known to be white. */
void eink_power_off(void);
void eink_power_on(void);

uint8_t *eink_framebuffer(void);            /* 1 = white                   */

/* Clean refresh (flashes): starts / renews the session.                   */
void eink_refresh_full(void);
/* The OTP hot-weather "fast full" measured SLOWER than the normal full on
 * this panel (display test dt-0.1.0: 1728 ms vs 1390 ms), so it is gone;
 * the name stays for callers and maps to eink_refresh_full().             */
void eink_refresh_full_fast(void);
/* Boot screen: 2.8.0 uses the clean (register) refresh as well.          */
void eink_boot_screen(void);
/* Show the framebuffer without a flash: starts the scan burst and returns
 * after the first scan (see eink_service / eink_settle).                  */
void eink_refresh_partial(void);
void eink_refresh_partial_clean(void);      /* same as partial since 2.8.0 */
/* Kept for callers; the whole frame is updated (only changed pixels are
 * driven anyway).                                                         */
void eink_refresh_partial_area(int x, int y, int w, int h);

/* 2.8.0-powerlab. eink_next_update_short(): the next partial is a lone
 * update (progress bar, status bar), so the boosters may go off 150 ms
 * after it instead of 750 ms - if eink_set_short_tail(true).
 * eink_set_power_hook(): called with true before the boosters start and
 * with false once they are off (BUCK1 PWM lease, time accounting).        */
void eink_next_update_short(void);
void eink_set_short_tail(bool on);
bool eink_analog_on(void);
void eink_set_power_hook(void (*hook)(bool analog));

/* Call every main-loop lap: delivers the next scan of a running burst,
 * switches the boosters off when the panel has been idle, retries after a
 * panel fault. Returns true while scans are still pending.                */
bool eink_service(void);
bool eink_settling(void);
void eink_settle(void);                     /* block until the burst ends  */

/* Work to run while the panel is busy or the driver is waiting (audio
 * decode pump, USB). Must not draw or refresh.                            */
void eink_set_idle_hook(void (*hook)(void));

/* ---- configuration (Device settings) ------------------------------------ */
void eink_set_ink(uint8_t pulses);          /* fast drive: 4..8 per pixel  */
void eink_set_halo(uint8_t radius);         /* edge clean-up: 0, 1 or 2 px */
void eink_set_spi_fast(bool on);            /* 20 MHz (default) / 10 MHz   */

/* The fast session is close to the driver's scan limit: the next refresh
 * should be eink_refresh_full().                                          */
bool eink_clean_due(void);

/* ---- health -------------------------------------------------------------- */
bool eink_failed(void);                     /* panel not answering         */
/* Two reset attempts failed: the caller may cycle the +3.3 V rail (when
 * nothing else is using it) and then call eink_recovered().               */
bool eink_wants_rail_cycle(void);
void eink_rail_cycled(void);

typedef struct {
    uint32_t scans;            /* panel activations in this session        */
    uint32_t since_clean;      /* partial scans since the last clean       */
    uint32_t last_busy_ms;     /* BUSY time of the last activation         */
    uint32_t last_full_ms;     /* BUSY time of the last clean refresh      */
    uint32_t faults;           /* panel faults since boot                  */
    uint32_t sessions;         /* sessions (clean refreshes) since boot    */
} eink_stats_t;
const eink_stats_t *eink_stats(void);

/* ---- 2.9.0: grayscale album art --------------------------------------------
 * The planner's ~104 KB comes from lend(need) (NULL = not now) and goes
 * back with give_back(); the lender calls eink_gray_reclaim() before it
 * reuses the memory. eink_gray_view(): the packed 2-bpp art view of the
 * frame about to be refreshed (gfx_gray_view), or NULL when the screen
 * has no art. The first refresh with a view switches the session to the
 * grayscale drive (one clean refresh).                                    */
#include <stddef.h>
void eink_gray_set_source(void *(*lend)(size_t), void (*give_back)(void));
void eink_gray_enable(bool on);
void eink_gray_reclaim(void);
void eink_gray_view(const uint8_t *packed, uint8_t x, uint8_t y, uint8_t w, uint8_t h);
bool eink_gray_active(void);

#endif /* EINK_H */
