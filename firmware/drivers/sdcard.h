/**
 * @file    sdcard.h
 * @brief   microSD over SDMMC1 (4-bit) through the TXS02612 level shifter.
 *          V2: the card is powered from the switched +3.3 V rail (power.c);
 *          there is no separate card LDO any more.
 *
 * Used two ways:
 *   - normal operation: FatFs mounts through this driver (diskio.c glue);
 *   - USB MSC mode: TinyUSB reads/writes raw blocks through the same API
 *     while FatFs is unmounted (host owns the filesystem).
 */
#ifndef SDCARD_H
#define SDCARD_H

#include <stdbool.h>
#include <stdint.h>

bool     sdcard_present(void);              /* mechanical card detect     */
bool     sdcard_init(void);                 /* enumerate (rail must be on)*/
void     sdcard_deinit(void);               /* SDMMC off                  */
void     sdcard_power_off(void);            /* deinit + pins hi-Z (rail off) */
void     sdcard_idle(void);                 /* 2.6.7 sleep: bus stopped, card powered */
bool     sdcard_ready(void);
/* Identity of the inserted card (hash of its CID register: maker, OEM,
 * name, serial, date) - 0 if none. Used to spot a card swapped during
 * sleep, when card detect is not monitored.                              */
uint32_t sdcard_card_id(void);

uint32_t sdcard_block_count(void);
uint32_t sdcard_block_size(void);           /* always 512                 */

bool sdcard_read (uint8_t *buf, uint32_t lba, uint32_t nblk);
bool sdcard_write(const uint8_t *buf, uint32_t lba, uint32_t nblk);

#endif /* SDCARD_H */
