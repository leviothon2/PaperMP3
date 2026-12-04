#pragma once

#include <stddef.h>
#include "gray_plan.h"

/* InkBoy gray_plan_parallel.h - same API. PORT: the STM32U575 has one core, so there is no worker:
 * every call is the serial planner. InkBoy's own fallback path does exactly this when internal RAM is
 * short, and its tests prove both paths produce identical masks, so fast_display.c is unchanged.
 * All 768 KB of U575 SRAM is single-cycle internal memory, so the PSRAM penalty that motivated the
 * second core on the ESP32-S3 doesn't exist here. */
bool gray_plan_parallel_init(void);
void gray_plan_parallel_deinit(void);
size_t gray_plan_parallel_acceleration_bytes(void);
bool gray_plan_parallel_active(void);

void gray_plan_parallel_seed(gray_plan_t *p, const uint8_t *binary);
void gray_plan_parallel_target(gray_plan_t *p, const uint8_t *binary, const uint8_t *game);
unsigned gray_plan_parallel_masks(const gray_plan_t *p, uint8_t *black, uint8_t *white);
unsigned gray_plan_parallel_prepare(gray_plan_t *p, const uint8_t *binary, const uint8_t *game,
                             uint8_t *black, uint8_t *white);
unsigned gray_plan_parallel_prepare_pair(gray_plan_t *p, const uint8_t *binary, const uint8_t *game,
                                  uint8_t *black, uint8_t *white, uint8_t *follow_black,
                                  uint8_t *follow_white, unsigned hold_mask);
void gray_plan_parallel_complete(gray_plan_t *p, const uint8_t *black, const uint8_t *white);
void gray_plan_parallel_complete_pair(gray_plan_t *p, const uint8_t *black, const uint8_t *white,
                               const uint8_t *follow_black, const uint8_t *follow_white);
