/**
 * @file    usb_descriptors.c
 * @brief   TinyUSB descriptors: mass storage (raw microSD). 2.9.5: the UAC2
 *          "USB DAC" configuration (PID 0x4002) is gone.
 */
#include "tusb.h"
#include "stm32u5xx.h"
#include <string.h>

#define USB_VID   0xCAFE            /* replace with a real VID for production */
#define USB_PID_MSC 0x4001

/* ---- device ------------------------------------------------------------ */

static tusb_desc_device_t const desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = 0x00,
    .bDeviceSubClass    = 0x00,
    .bDeviceProtocol    = 0x00,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = USB_VID,
    .idProduct          = USB_PID_MSC,
    .bcdDevice          = 0x0100,
    .iManufacturer      = 1,
    .iProduct           = 2,
    .iSerialNumber      = 3,
    .bNumConfigurations = 1,
};

uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *)&desc_device;
}

/* ---- configuration ------------------------------------------------------- */

enum { ITF_NUM_MSC = 0, ITF_NUM_MSC_TOTAL };

#define EPNUM_MSC_OUT  0x01
#define EPNUM_MSC_IN   0x81

#define CONFIG_MSC_LEN (TUD_CONFIG_DESC_LEN + TUD_MSC_DESC_LEN)

static uint8_t const desc_cfg_msc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_MSC_TOTAL, 0, CONFIG_MSC_LEN,
                          0x80, 100),
    TUD_MSC_DESCRIPTOR(ITF_NUM_MSC, 0, EPNUM_MSC_OUT, EPNUM_MSC_IN, 64),
};

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return desc_cfg_msc;
}

/* ---- strings ---------------------------------------------------------------- */

static char const *string_desc_arr[] = {
    (const char[]){ 0x09, 0x04 },        /* 0: English (US)               */
    "eink-mp3",                          /* 1: manufacturer               */
    "E-ink MP3 Player",                  /* 2: product                    */
    NULL,                                /* 3: serial = chip UID (below)  */
};

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    static uint16_t desc_str[32];
    uint8_t len;

    if (index == 0) {
        memcpy(&desc_str[1], string_desc_arr[0], 2);
        len = 1;
    } else {
        if (index >= sizeof string_desc_arr / sizeof string_desc_arr[0])
            return NULL;
        if (index == 3) {
            /* Serial = 96-bit unique device ID, hex - lets a host keep
             * per-device settings for several players.                   */
            static const char hex[] = "0123456789ABCDEF";
            const uint32_t uid[3] = { *(const uint32_t *)UID_BASE,
                                      *(const uint32_t *)(UID_BASE + 4),
                                      *(const uint32_t *)(UID_BASE + 8) };
            len = 24;
            for (uint8_t i = 0; i < 24; i++)
                desc_str[1 + i] = (uint16_t)hex[(uid[i / 8] >> (28 - 4 * (i % 8))) & 0xF];
        } else {
            const char *s = string_desc_arr[index];
            len = (uint8_t)strlen(s);
            if (len > 31) len = 31;
            for (uint8_t i = 0; i < len; i++) desc_str[1 + i] = (uint16_t)s[i];
        }
    }
    desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * len + 2));
    return desc_str;
}
