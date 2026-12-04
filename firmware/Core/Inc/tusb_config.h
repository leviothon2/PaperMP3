/**
 * @file    tusb_config.h
 * @brief   TinyUSB configuration - STM32U5 FS device, MSC (2.9.5: no UAC2).
 */
#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H

#define CFG_TUSB_MCU                 OPT_MCU_STM32U5
#define CFG_TUSB_OS                  OPT_OS_NONE
#define CFG_TUD_ENABLED              1
#define CFG_TUSB_RHPORT0_MODE        (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)

#define CFG_TUD_ENDPOINT0_SIZE       64

/* Mass storage only.                                                     */
#define CFG_TUD_MSC                  1
#define CFG_TUD_AUDIO                0   /* 2.9.5: USB DAC removed */
#define CFG_TUD_CDC                  0
#define CFG_TUD_HID                  0

/* MSC: one big bounce buffer = fewer, larger SD transactions.            */
#define CFG_TUD_MSC_EP_BUFSIZE       4096

#endif /* TUSB_CONFIG_H */
