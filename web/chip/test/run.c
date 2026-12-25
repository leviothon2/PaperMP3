// Runs a firmware file without a browser: run firmware.bin seconds [out.pgm] [script] [file=path/on/card ...]
// script: letters press buttons one second apart: p play, s skip, b back, u volume up, d volume down, P hold play, . wait
#include "../board.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static uint8_t *slurp(const char *p, uint32_t *n) { FILE *f = fopen(p, "rb"); if (!f) { perror(p); exit(1); } fseek(f, 0, SEEK_END); *n = (uint32_t)ftell(f); rewind(f); uint8_t *b = malloc(*n + 1); if (fread(b, 1, *n, f) != *n) exit(1); fclose(f); return b; }
static FILE *s_wav; static double s_peak; static uint32_t s_frames;
static void step(uint32_t ms) { static float a[2 * 8192]; for (uint32_t t = 0; t < ms; t += 10) { chip_run(10000); uint32_t n; while ((n = chip_audio(a, 8192))) { s_frames += n; for (uint32_t i = 0; i < 2 * n; i++) { if (a[i] > s_peak) s_peak = a[i]; short v = (short)(a[i] * 32767 * 8 > 32767 ? 32767 : a[i] * 32767 * 8 < -32768 ? -32768 : a[i] * 32767 * 8); if (s_wav) fwrite(&v, 2, 1, s_wav); } } const char *l = chip_log_take(); if (*l) fputs(l, stdout); } }
static void shot(const char *p) { FILE *f = fopen(p, "wb"); const float *k = chip_ink(); fprintf(f, "P5 200 200 255\n"); for (int i = 0; i < 40000; i++) fputc((int)(k[i] * 255), f); fclose(f); }
int main(int c, char **v) {
    uint32_t n; uint8_t *fw = slurp(v[1], &n); chip_erase(); chip_load(0, fw, n); fat_format(64, "PAPERMP3"); for (int i = 5; i < c; i++) { char *e = strchr(v[i], '='); *e = 0; uint32_t m; uint8_t *d = slurp(v[i], &m); if (!fat_add(e + 1, d, m)) printf("card full: %s\n", e + 1); }
    s_wav = fopen("/tmp/chip.raw", "wb"); clock_t t0 = clock(); chip_card(1); chip_power_on(); step((uint32_t)(atof(v[2]) * 1000)); char nm[300]; if (c > 3) shot(v[3]);
    const char *s = c > 4 ? v[4] : ""; for (int i = 0; s[i]; i++) { static const char *k = "psbdu"; const char *q = strchr(k, s[i]); int b = q ? (int)(q - k) : s[i] == 'P' ? 0 : -1; if (b >= 0) { chip_button(b, 1); step(s[i] == 'P' ? 900 : 90); chip_button(b, 0); } step(1500); snprintf(nm, sizeof nm, "%s.%02d.pgm", v[3], i); shot(nm); }
    double el = (double)(clock() - t0) / CLOCKS_PER_SEC; printf("clock %u Hz, scans %u, flashes %u, card %u read %u written, stopped %u, asleep %u, %u M instructions, %u audio frames at %u Hz (peak %.4f), %.2f s of computer time, pc %08X\n", chip_stat(0), chip_stat(1), chip_stat(2), chip_stat(3), chip_stat(4), chip_stat(5), chip_stat(6), chip_stat(7), s_frames, chip_audio_rate(), s_peak, el, chip_stat(9));
}
