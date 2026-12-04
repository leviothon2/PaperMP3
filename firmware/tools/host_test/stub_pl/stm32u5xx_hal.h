/* host-test stand-in for the STM32 HAL (power lab test): tick + PRIMASK */
#pragma once
#include <stdint.h>
#include <stdbool.h>
uint32_t HAL_GetTick(void);
static inline uint32_t __get_PRIMASK(void) { return 0; }
static inline void __disable_irq(void) { }
static inline void __enable_irq(void) { }
static inline void __set_PRIMASK(uint32_t v) { (void)v; }
