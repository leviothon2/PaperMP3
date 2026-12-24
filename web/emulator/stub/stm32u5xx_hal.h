/* Minimal STM32U5 HAL stub so app/ui.c and drivers/buttons.c compile to WebAssembly. */
#pragma once
#include <stdint.h>

typedef struct { uint32_t dummy; } GPIO_TypeDef;

typedef struct {
    uint32_t Pin;
    uint32_t Mode;
    uint32_t Pull;
    uint32_t Speed;
    uint32_t Alternate;
} GPIO_InitTypeDef;

#define GPIO_PIN_0   ((uint16_t)(1u << 0))
#define GPIO_PIN_2   ((uint16_t)(1u << 2))
#define GPIO_PIN_4   ((uint16_t)(1u << 4))
#define GPIO_PIN_12  ((uint16_t)(1u << 12))
#define GPIO_PIN_13  ((uint16_t)(1u << 13))

#define GPIO_PIN_RESET 0
#define GPIO_PIN_SET   1

#define GPIO_MODE_IT_RISING_FALLING 0u
#define GPIO_NOPULL                 0u

#define EXTI0_IRQn   0
#define EXTI2_IRQn   2
#define EXTI4_IRQn   4
#define EXTI12_IRQn  12
#define EXTI13_IRQn  13

#define __HAL_RCC_GPIOB_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOC_CLK_ENABLE() ((void)0)
#define __disable_irq()              ((void)0)
#define __enable_irq()               ((void)0)

static inline void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *init) { (void)port; (void)init; }
static inline void HAL_NVIC_SetPriority(int irqn, uint32_t preempt, uint32_t sub) { (void)irqn; (void)preempt; (void)sub; }
static inline void HAL_NVIC_EnableIRQ(int irqn) { (void)irqn; }

uint32_t HAL_GetTick(void);
int      HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin);
void     NVIC_SystemReset(void);
