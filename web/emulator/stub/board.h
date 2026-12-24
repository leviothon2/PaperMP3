/* web_emu stand-in for board.h: button pins and charge defaults used by ui.c and buttons.c */
#pragma once

#define GPIOB                      ((GPIO_TypeDef *)1u)
#define GPIOC                      ((GPIO_TypeDef *)2u)

#define BTN_SW1_PORT               GPIOB        /* play/pause/select */
#define BTN_SW1_PIN                GPIO_PIN_12  /* EXTI12 */
#define BTN_SW2_PORT               GPIOB        /* next / menu down  */
#define BTN_SW2_PIN                GPIO_PIN_13  /* EXTI13 */
#define BTN_SW3_PORT               GPIOC        /* prev / menu up / back */
#define BTN_SW3_PIN                GPIO_PIN_2   /* EXTI2  */
#define BTN_SW4_PORT               GPIOC        /* volume down */
#define BTN_SW4_PIN                GPIO_PIN_0   /* EXTI0  */
#define BTN_SW5_PORT               GPIOC        /* volume up   */
#define BTN_SW5_PIN                GPIO_PIN_4   /* EXTI4  */

#define BATT_CHARGE_MA_DEFAULT     350u
#define BATT_CHARGE_MA_NO_NTC_MAX  350u
