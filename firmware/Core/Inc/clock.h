/**
 * @file    clock.h
 * @brief   2.8.0-powerlab: two CPU clock speeds (system_clock.c).
 *
 *   BOOST   PLL1 160 MHz, voltage range 1 (2.7.1's only clock)
 *   CRUISE  mode 0: PLL1 48 MHz (VCO 192 MHz), voltage range 3
 *           mode 1: PLL1 stays at 160 MHz / range 1, AHB divided by 4
 *                   (40 MHz) - the fallback if range changes misbehave
 *
 * Nothing the audio, SD, I2C or USB peripherals clock from depends on
 * SYSCLK (SAI <- AUDIOCLK pin, SDMMC/USB <- HSI48, I2C1 <- HSI16), so a
 * switch only touches the CPU, the buses, SysTick (HAL_InitTick), TIM2
 * (port_timer_retime) and the panel SPI prescaler (recomputed per write).
 * Switches are made from the main loop only, never from an ISR or from
 * inside the e-ink idle hook.
 */
#ifndef CLOCK_H
#define CLOCK_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { CLK_BOOST = 0, CLK_CRUISE = 1 } clk_mode_t;

/* Switch now. `cruise_ahb` picks cruise mode 1. Returns false (and stays
 * at, or goes back to, BOOST) if the HAL refuses a step.                 */
bool clk_set(clk_mode_t mode, bool cruise_ahb);
clk_mode_t clk_mode(void);
/* After Stop 2 (running on HSI16, PLL off): bring back the mode that was
 * active before the sleep.                                               */
bool clk_restore_after_stop(void);
/* SystemClock_Config() ran (boot, deep-sleep wake): we are at BOOST.     */
void clk_note_boost(void);

#endif /* CLOCK_H */
