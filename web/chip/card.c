// Builds a FAT32 card with long file names, so the firmware finds a card like one prepared on a computer.
#include "board.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#define RES 32u
static uint32_t s_total, s_spf, s_data, s_next, s_clusters; static uint32_t *s_fat; static int s_short;
static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); } static void w32(uint8_t *p, uint32_t v) { w16(p, v); w16(p + 2, v >> 16); }
#define SPC 1u                                                                     // 512-byte clusters: FAT32 needs at least 65,525 of them
static uint32_t lba(uint32_t c) { return s_data + (c - 2) * SPC; }
static void fat_put(uint32_t c, uint32_t v) { s_fat[c] = v; uint8_t b[512]; for (int k = 0; k < 2; k++) { uint32_t s = RES + (uint32_t)k * s_spf + c / 128; card_read(s, b); w32(b + c % 128 * 4, v); card_write(s, b); } }
static uint32_t chain(uint32_t n) {                                                // n clusters in a row
    if (!n || s_next + n > s_clusters + 2) return 0; uint32_t f = s_next; s_next += n; for (uint32_t i = 0; i < n; i++) s_fat[f + i] = i + 1 < n ? f + i + 1 : 0x0FFFFFFF;
    uint8_t b[512]; for (uint32_t s = f / 128; s <= (f + n - 1) / 128; s++) { for (int i = 0; i < 128; i++) w32(b + 4 * i, s_fat[s * 128 + (uint32_t)i]); card_write(RES + s, b); card_write(RES + s_spf + s, b); } return f;
}
void fat_format(uint32_t mb, const char *label) {
    s_total = mb * 2048; card_clear(s_total); s_spf = (s_total - RES + 2 * 1) / (128 * SPC + 2) + 1; s_data = RES + 2 * s_spf; s_clusters = (s_total - s_data) / SPC; free(s_fat); s_fat = calloc(s_spf * 128 + 128, 4); s_next = 3; s_short = 0;
    uint8_t b[512] = { 0xEB, 0x58, 0x90, 'M', 'S', 'W', 'I', 'N', '4', '.', '1' }; w16(b + 11, 512); b[13] = SPC; w16(b + 14, RES); b[16] = 2; b[21] = 0xF8; w16(b + 24, 63); w16(b + 26, 255); w32(b + 32, s_total); w32(b + 36, s_spf); w32(b + 44, 2); w16(b + 48, 1); w16(b + 50, 6); b[64] = 0x80; b[66] = 0x29; w32(b + 67, 0x20261225); memset(b + 71, ' ', 11); memcpy(b + 71, label, strlen(label) > 11 ? 11 : strlen(label)); memcpy(b + 82, "FAT32   ", 8); b[510] = 0x55; b[511] = 0xAA; card_write(0, b); card_write(6, b);
    memset(b, 0, 512); w32(b, 0x41615252); w32(b + 484, 0x61417272); w32(b + 488, 0xFFFFFFFF); w32(b + 492, 0xFFFFFFFF); w32(b + 508, 0xAA550000); card_write(1, b); card_write(7, b); fat_put(0, 0x0FFFFFF8); fat_put(1, 0x0FFFFFFF); fat_put(2, 0x0FFFFFFF);
}
static uint32_t find(uint32_t dir, const char *name, int len, uint32_t *size) {    // by long name
    char ln[261]; int have = 0; uint8_t b[512]; memset(ln, 0, sizeof ln);
    for (uint32_t c = dir; c >= 2 && c < 0x0FFFFFF8; c = s_fat[c]) { card_read(lba(c), b); for (int i = 0; i < 16; i++) { uint8_t *e = b + 32 * i; if (!e[0]) return 0; if (e[0] == 0xE5) continue;
        if (e[11] == 15) { int o = ((e[0] & 31) - 1) * 13; static const uint8_t p[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 }; if (e[0] & 0x40) { memset(ln, 0, sizeof ln); have = 1; } for (int k = 0; k < 13; k++) if (o + k < 260) { uint32_t u = e[p[k]] | (uint32_t)e[p[k] + 1] << 8; ln[o + k] = u == 0xFFFF ? 0 : u < 128 ? (char)u : '_'; } continue; }
        if (have && (int)strlen(ln) == len && !strncmp(ln, name, (size_t)len)) { if (size) *size = e[28] | (uint32_t)e[29] << 8 | (uint32_t)e[30] << 16 | (uint32_t)e[31] << 24; return e[26] | (uint32_t)e[27] << 8 | (uint32_t)e[20] << 16 | (uint32_t)e[21] << 24; } have = 0; } }
    return 0;
}
static int utf16(const char *s, int len, uint16_t *o) { int n = 0; for (int i = 0; i < len && n < 254;) { uint32_t c = (uint8_t)s[i++]; if (c >= 0xF0 && i + 2 < len) { c = (c & 7) << 18 | (s[i] & 63u) << 12 | (s[i + 1] & 63u) << 6 | (s[i + 2] & 63u); i += 3; } else if (c >= 0xE0 && i + 1 < len) { c = (c & 15) << 12 | (s[i] & 63u) << 6 | (s[i + 1] & 63u); i += 2; } else if (c >= 0xC0 && i < len) { c = (c & 31) << 6 | (s[i] & 63u); i++; } if (c > 0xFFFF) { c -= 0x10000; o[n++] = (uint16_t)(0xD800 | c >> 10); c = 0xDC00 | (c & 1023); } if (c < 32 || strchr("\"*:<>?|\\", (int)(c < 128 ? c : 'a'))) c = '_'; o[n++] = (uint16_t)c; } return n; }
static int entry(uint32_t dir, const char *name, int len, uint8_t attr, uint32_t first, uint32_t size) {
    uint16_t u[256]; int n = utf16(name, len, u), parts = n / 13 + (n % 13 != 0); u[n] = 0; uint8_t rec[21 * 32], *r = rec; char sh[12]; snprintf(sh, sizeof sh, "F%07dBIN", s_short++); if (attr == 16) memcpy(sh + 8, "   ", 3); uint8_t sum = 0; for (int i = 0; i < 11; i++) sum = (uint8_t)((sum >> 1 | sum << 7) + sh[i]);
    static const uint8_t p[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    for (int k = parts; k >= 1; k--, r += 32) { memset(r, 0, 32); r[0] = (uint8_t)(k | (k == parts ? 0x40 : 0)); r[11] = 15; r[13] = sum; for (int j = 0; j < 13; j++) { int x = (k - 1) * 13 + j; w16(r + p[j], x < n ? u[x] : x == n ? 0 : 0xFFFF); } }
    memset(r, 0, 32); memcpy(r, sh, 11); r[11] = attr; w16(r + 14, 12 << 11); w16(r + 16, 46 << 9 | 12 << 5 | 25); w16(r + 18, 46 << 9 | 12 << 5 | 25); w16(r + 22, 12 << 11); w16(r + 24, 46 << 9 | 12 << 5 | 25); w16(r + 20, first >> 16); w16(r + 26, first); w32(r + 28, size); r += 32;
    int need = parts + 1, got = 0; uint8_t b[512]; uint32_t c = dir;
    for (;;) { card_read(lba(c), b); for (int i = 0; i < 16 && got < need; i++) if (!b[32 * i]) { memcpy(b + 32 * i, rec + 32 * got++, 32); } card_write(lba(c), b); if (got == need) return 1; if (s_fat[c] < 0x0FFFFFF8 && s_fat[c]) c = s_fat[c]; else { uint32_t nc = chain(1); if (!nc) return 0; memset(b, 0, 512); card_write(lba(nc), b); fat_put(c, nc); c = nc; } }
}
int fat_add(const char *path, const uint8_t *data, uint32_t len) {                 // makes the folders on the way; returns 1 when it fitted
    uint32_t dir = 2; const char *s = path; while (*s == '/') s++;
    for (const char *e; (e = strchr(s, '/')); s = e + 1) { int n = (int)(e - s); uint32_t c = find(dir, s, n, NULL); if (!c) { c = chain(1); if (!c) return 0; uint8_t b[512] = { 0 }; memset(b, ' ', 11); b[0] = '.'; b[11] = 16; w16(b + 20, c >> 16); w16(b + 26, c); memset(b + 32, ' ', 11); b[32] = b[33] = '.'; b[43] = 16; uint32_t up = dir == 2 ? 0 : dir; w16(b + 52, up >> 16); w16(b + 58, up); card_write(lba(c), b); if (!entry(dir, s, n, 16, c, 0)) return 0; } dir = c; }
    if (!*s) return 1; uint32_t n = (len + 511) / 512, f = n ? chain(n) : 0; if (n && !f) return 0; for (uint32_t i = 0; i < n; i++) { uint8_t b[512] = { 0 }; uint32_t k = len - i * 512; memcpy(b, data + i * 512, k > 512 ? 512 : k); card_write(lba(f + i), b); } return entry(dir, s, (int)strlen(s), 32, f, len);
}
