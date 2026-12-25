// Settings and the interface to the page
#pragma once
#include <stdint.h>
#define CPI 2              // average clock cycles per instruction: slower than the real core, so slow computers keep up
#define INK_RATE 0.0045f   // how fast the ink moves, per volt and millisecond
void card_clear(uint32_t sectors); void card_read(uint32_t lba, uint8_t *d); void card_write(uint32_t lba, const uint8_t *s);
void chip_power_on(void); void chip_erase(void); void chip_load(uint32_t offset, const uint8_t *d, uint32_t n); uint32_t chip_run(uint32_t us);
void chip_button(int b, int down); void chip_headphones(int in); void chip_card(int in); void chip_battery(int mv);
const float *chip_ink(void); uint32_t chip_ink_event(void); uint32_t chip_audio(float *out, uint32_t max); uint32_t chip_audio_rate(void); uint32_t chip_stat(int k); const char *chip_log_take(void); void chip_logf(const char *f, ...);
void fat_format(uint32_t megabytes, const char *label); int fat_add(const char *path, const uint8_t *data, uint32_t len);
