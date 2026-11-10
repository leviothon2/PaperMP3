/**
 * @file    sdcard.c
 * @brief   SDMMC1 4-bit driver (HAL-based, polled with IDMA).
 *
 * Electrical notes (STM32U575_wiring_and_pinmap.md §6):
 *   - No MCU pull-ups on CMD/DAT: the TXS02612 provides bus pull-ups on
 *     both of its sides. GPIOs are configured GPIO_NOPULL on purpose.
 *   - Bus clock 24 MHz (48 MHz kernel / 2): comfortably inside the
 *     shifter's high-speed range while easing the BUCK2 load-transient
 *     budget flagged in the PMIC analysis.
 *   - V2: card power = switched +3.3 V rail (nPM1300 BUCK2 via PC3), owned
 *     by power.c. Before the rail is dropped, sdcard_power_off() parks
 *     the SDMMC pins in analog mode so nothing back-feeds the TXS02612.
 *   - Card detect has an external 330k pull-up to 1.8 V; the internal
 *     ~40k pull-up v1 enabled cost ~45 uA with a card inserted.
 */
#include "sdcard.h"
#include "board.h"
#include "stm32u5xx_hal.h"

static SD_HandleTypeDef s_sd;
static bool s_ready;

bool sdcard_present(void)
{
    /* Mechanical switch closes to GND when a card is inserted.           */
    return HAL_GPIO_ReadPin(SD_CD_PORT, SD_CD_PIN) == GPIO_PIN_RESET;
}

static void cd_gpio_init(void)
{
    GPIO_InitTypeDef g = { 0 };
    __HAL_RCC_GPIOC_CLK_ENABLE();

    /* Card detect: external 330k pull-up, EXTI for hot-plug.             */
    g.Mode = GPIO_MODE_IT_RISING_FALLING;
    g.Pull = GPIO_NOPULL;
    g.Pin  = SD_CD_PIN;
    HAL_GPIO_Init(SD_CD_PORT, &g);
    HAL_NVIC_SetPriority(SD_CD_EXTI_IRQn, 10, 0);
    HAL_NVIC_EnableIRQ(SD_CD_EXTI_IRQn);
}

static void bus_pins(bool active)
{
    GPIO_InitTypeDef g = { 0 };
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();

    /* Bus pins: AF12, no pulls (TXS02612 owns line biasing) - or analog
     * (hi-Z, no input buffer) while the card rail is off.                */
    g.Mode      = active ? GPIO_MODE_AF_PP : GPIO_MODE_ANALOG;
    g.Pull      = GPIO_NOPULL;
    g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = SD_AF;
    g.Pin = SD_D0_PIN | SD_D1_PIN | SD_D2_PIN | SD_D3_PIN | SD_CLK_PIN;
    HAL_GPIO_Init(GPIOC, &g);
    g.Pin = SD_CMD_PIN;
    HAL_GPIO_Init(GPIOD, &g);
}

bool sdcard_init(void)
{
    static bool cd_done;
    if (!cd_done) { cd_gpio_init(); cd_done = true; }

    if (!sdcard_present()) return false;
    if (s_ready) return true;

    bus_pins(true);
    HAL_Delay(2);                       /* card VDD ramp + 1 ms           */

    __HAL_RCC_SDMMC1_CLK_ENABLE();

    s_sd.Instance                 = SDMMC1;
    s_sd.Init.ClockEdge           = SDMMC_CLOCK_EDGE_RISING;
    s_sd.Init.ClockPowerSave      = SDMMC_CLOCK_POWER_SAVE_ENABLE;
    s_sd.Init.BusWide             = SDMMC_BUS_WIDE_4B;
    s_sd.Init.HardwareFlowControl = SDMMC_HARDWARE_FLOW_CONTROL_ENABLE;
    /* Kernel = 48 MHz (HSI48/ICLK); div 2 -> 24 MHz bus.                 */
    s_sd.Init.ClockDiv            = 1;

    if (HAL_SD_Init(&s_sd) != HAL_OK) {
        sdcard_deinit();
        return false;
    }
    s_ready = true;
    return true;
}

void sdcard_deinit(void)
{
    if (s_ready) HAL_SD_DeInit(&s_sd);
    s_ready = false;
}

void sdcard_power_off(void)
{
    sdcard_deinit();
    __HAL_RCC_SDMMC1_CLK_DISABLE();
    bus_pins(false);
}

/* 2.6.7: card left powered through Stop 2. The SDMMC clock and kernel
 * are stopped (no SDCLK = the card's standby current, typically 0.1-0.3
 * mA), CMD/DAT go analog (the TXS02612 holds them high with its own
 * pull-ups) and CLK is driven low so the shifter's CLKA input is never
 * left floating. sdcard_init() re-runs the full identification (CMD0
 * first), so no power-on reset is needed.                                 */
void sdcard_idle(void)
{
    sdcard_deinit();
    __HAL_RCC_SDMMC1_CLK_DISABLE();
    bus_pins(false);
    GPIO_InitTypeDef g = { 0 };
    HAL_GPIO_WritePin(GPIOC, SD_CLK_PIN, GPIO_PIN_RESET);
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    g.Pin   = SD_CLK_PIN;
    HAL_GPIO_Init(GPIOC, &g);
}

bool sdcard_ready(void) { return s_ready; }

uint32_t sdcard_card_id(void)
{
    HAL_SD_CardCIDTypeDef cid;
    if (!s_ready || HAL_SD_GetCardCID(&s_sd, &cid) != HAL_OK) return 0;
    uint32_t h = 2166136261u;                   /* FNV-1a over the fields  */
    const uint32_t f[6] = { cid.ManufacturerID, cid.OEM_AppliID, cid.ProdName1,
                            cid.ProdName2, cid.ProdSN, cid.ManufactDate };
    for (int i = 0; i < 6; i++) { h ^= f[i]; h *= 16777619u; }
    return h ? h : 1u;
}

uint32_t sdcard_block_count(void)
{
    HAL_SD_CardInfoTypeDef ci;
    if (!s_ready || HAL_SD_GetCardInfo(&s_sd, &ci) != HAL_OK) return 0;
    return ci.LogBlockNbr;
}

uint32_t sdcard_block_size(void) { return 512u; }

static bool wait_transfer_done(uint32_t timeout_ms)
{
    uint32_t t0 = HAL_GetTick();
    while (HAL_SD_GetCardState(&s_sd) != HAL_SD_CARD_TRANSFER) {
        if (HAL_GetTick() - t0 > timeout_ms) return false;
    }
    return true;
}

bool sdcard_read(uint8_t *buf, uint32_t lba, uint32_t nblk)
{
    if (!s_ready) return false;
    if (HAL_SD_ReadBlocks(&s_sd, buf, lba, nblk, 1000) != HAL_OK)
        return false;
    return wait_transfer_done(1000);
}

bool sdcard_write(const uint8_t *buf, uint32_t lba, uint32_t nblk)
{
    if (!s_ready) return false;
    if (HAL_SD_WriteBlocks(&s_sd, (uint8_t *)buf, lba, nblk, 2000) != HAL_OK)
        return false;
    return wait_transfer_done(2000);
}
