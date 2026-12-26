// The STM32U575 around the core, and the chips wired to it on the V2 board: e-paper controller, power chip, DAC and SD card.
// Only what firmware for this board uses is modelled. Registers without behaviour simply keep what was written.
#include "cpu.h"
#include "board.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

// ---------------------------------------------------------------- time: cpu.cycles always counts 160 MHz ticks
#define US(x) ((uint64_t)(x) * 160u)
static uint32_t s_sysclk = 4000000, s_hclk = 4000000;
static uint8_t s_sram4[16384], s_bkp[2048];

static struct { uint32_t at; uint32_t v; } s_misc[1024];                         // open-addressed store for plain registers
static uint32_t *plain(uint32_t a) { uint32_t h = (a >> 2) * 2654435761u >> 22; while (s_misc[h].at && s_misc[h].at != a) h = (h + 1) & 1023; s_misc[h].at = a; return &s_misc[h].v; }

// ---------------------------------------------------------------- messages for the page
static char s_log[8192]; static uint32_t s_logn;
void chip_logf(const char *f, ...) { char b[256]; va_list a; va_start(a, f); int n = vsnprintf(b, sizeof b, f, a); va_end(a); if (n > 255) n = 255; if (s_logn + (uint32_t)n + 2 > sizeof s_log) return; memcpy(s_log + s_logn, b, (size_t)n); s_logn += (uint32_t)n; s_log[s_logn++] = '\n'; s_log[s_logn] = 0; }
const char *chip_log_take(void) { static char out[8192]; memcpy(out, s_log, s_logn); out[s_logn] = 0; s_logn = 0; return out; }

// ---------------------------------------------------------------- events
enum { EV_SYSTICK, EV_TIM2, EV_PANEL, EV_SAI, EV_DMA1, EV_SD, EV_RTC, EV_HP, EV_COUNT };
static uint64_t s_ev[EV_COUNT];
static void event(int e, uint64_t at) { s_ev[e] = at; if (at < cpu_until) cpu_until = at; }

// ---------------------------------------------------------------- interrupts
enum { I_RTC = 2, I_EXTI0 = 11, I_DMA0 = 29, I_TIM2 = 45, I_SPI1 = 59, I_SDMMC1 = 78 };
static uint32_t s_en[4], s_pend[4], s_lvl[4], s_act[4], s_syspend, s_sysact, s_aircr; static uint8_t s_ipr[128], s_shpr[16];
static uint32_t s_cfsr, s_hfsr, s_shcsr, s_bfar, s_scr, s_ccr = 0x201, s_cpacr;
static uint32_t s_stcsr, s_stload; static uint64_t s_stat;
static void line(int n, bool on) { uint32_t b = 1u << (n & 31); if (on) s_lvl[n >> 5] |= b; else s_lvl[n >> 5] &= ~b; if (on) cpu_irq_check = true; }
static int prio(int e) { if (e < 4) return e == 1 ? -3 : e == 2 ? -2 : -1; return e < 16 ? s_shpr[e] : s_ipr[e - 16]; }
static int active_prio(void) { int p = 256; for (int e = 1; e < 16; e++) if (s_sysact >> e & 1 && prio(e) < p) p = prio(e); for (int w = 0; w < 4; w++) for (uint32_t m = s_act[w]; m; m &= m - 1) { int q = s_ipr[w * 32 + __builtin_ctz(m)]; if (q < p) p = q; } return p; }
int nvic_next(void) {
    int best = 0, bp = 256;
    for (int e = 2; e < 16; e++) if (s_syspend >> e & 1 && prio(e) < bp) { bp = prio(e); best = e; }
    for (int w = 0; w < 4; w++) for (uint32_t m = (s_pend[w] | (s_lvl[w] & ~s_act[w])) & s_en[w]; m; m &= m - 1) { int i = w * 32 + __builtin_ctz(m); if (s_ipr[i] < bp) { bp = s_ipr[i]; best = i + 16; } }
    if (!best) return 0;
    int ap = active_prio(); if (cpu.basepri && (int)cpu.basepri < ap) ap = (int)cpu.basepri;
    if (bp >= ap) return 0; cpu.wfi = false;                                      // wakes even when PRIMASK holds the handler back
    if (cpu.primask && bp > -1) return 0; if (cpu.faultmask && bp >= -1) return 0; return best;
}
void nvic_taken(int e) { if (e < 16) { s_syspend &= ~(1u << e); s_sysact |= 1u << e; } else { e -= 16; s_pend[e >> 5] &= ~(1u << (e & 31)); s_act[e >> 5] |= 1u << (e & 31); } }
void nvic_returned(int e) { if (e < 16) s_sysact &= ~(1u << e); else { e -= 16; s_act[e >> 5] &= ~(1u << (e & 31)); } }

static int s_faults; static bool s_locked;
void soc_fault(const char *what, uint32_t pc, uint32_t addr) {
    if (s_faults++ < 20) chip_logf("Fault: %s (at %08X, %08X)", what, pc, addr);
    s_cfsr |= 0x10000; s_hfsr |= 0x40000000;
    if (active_prio() <= -1 || cpu.faultmask) { if (!s_locked) chip_logf("The processor locked up. Restart it or load other firmware."); s_locked = true; cpu.halted = true; return; }
    cpu_exception(3);
}
static void bus_fault(uint32_t a) { static uint32_t last; if (a != last) { last = a; chip_logf("Read or write outside memory: %08X from %08X", a, cpu.r[15]); } s_cfsr |= 0x8200; s_bfar = a; s_hfsr |= 0x40000000; s_syspend |= 1u << 3; cpu_irq_check = true; }

// ---------------------------------------------------------------- pins and external interrupts
static struct { uint32_t mode, odr, ext, r[16]; } s_gpio[8]; static uint32_t s_rtsr, s_ftsr, s_rpr, s_fpr, s_imr, s_exticr[4];
static void exti_lines(void) { for (int i = 0; i < 16; i++) line(I_EXTI0 + i, ((s_rpr | s_fpr) & s_imr) >> i & 1); }
static void pin_in(int port, int pin, bool lv) {
    uint32_t b = 1u << pin; if (!(s_gpio[port].ext & b) == !lv) return; s_gpio[port].ext ^= b; cpu.stores++;
    if ((s_exticr[pin >> 2] >> (pin & 3) * 8 & 0xFF) == (uint32_t)port) { if (lv && s_rtsr & b) s_rpr |= b; if (!lv && s_ftsr & b) s_fpr |= b; exti_lines(); }
}
static uint32_t gpio_idr(int p) { uint32_t out = 0; for (int i = 0; i < 16; i++) if ((s_gpio[p].mode >> 2 * i & 3) == 1) out |= 1u << i; return (s_gpio[p].odr & out) | (s_gpio[p].ext & ~out); }
static void panel_reset(void); static void codec_reset(bool held);
static void gpio_out(int p, uint32_t v) { uint32_t ch = s_gpio[p].odr ^ v; s_gpio[p].odr = v; if (p == 0 && ch & 4 && !(v & 4)) panel_reset(); if (p == 1 && ch & 1) codec_reset(!(v & 1)); }

// ---------------------------------------------------------------- SSD1681 e-paper controller and the ink itself
static struct { uint8_t ram[2][5000], lut[153], cmd, x0, x1, entry, ctl, src[3]; uint16_t y0, y1, x, y; uint32_t n; bool busy, sleep, tb; } P;
static float s_ink[40000]; static uint32_t s_ink_gen, s_scans, s_fulls, s_ink_dirty; static uint8_t s_act_ctl;

static void panel_reset(void) { P.busy = false; P.sleep = false; P.cmd = 0; pin_in(0, 1, false); s_ev[EV_PANEL] = ~0ull; }
static float volts(uint32_t sel) {                                               // source voltage for a LUT phase; positive drives to black
    if (sel == 0) return 0; if (sel == 2) { uint8_t c = P.src[2]; return -(c >= 0x32 ? 15.0f : c >= 0x2A ? 13.0f : c >= 0x22 ? 11.0f : 9.0f); }
    uint8_t c = P.src[sel == 1 ? 0 : 1]; if (c >= 0x8E) return 2.4f + (c - 0x8E) * 0.1f; if (c >= 0x23) return 9.0f + (c - 0x23) * 0.2f; return 15.0f;
}
static uint32_t panel_run(uint8_t ctl) {                                         // applies one activation; returns its length in microseconds
    if (!(ctl & 4)) return ctl == 0xC0 ? 12000 : ctl == 3 ? 8000 : 3000;
    float imp[4] = { 0 }, total = 0; float seq[4][96]; int ns = 0; bool flash = false;
    for (int g = 0; g < 12; g++) {
        const uint8_t *t = P.lut + 60 + 7 * g; uint32_t fr = P.lut[144 + g / 2] >> (g & 1 ? 0 : 4) & 15; float ms = 1000.0f / (25.0f * (float)(fr ? (fr > 8 ? 8 : fr) : 2));
        if (!(t[0] | t[1] | t[3] | t[4])) continue;
        for (int r = 0; r <= t[6]; r++) for (int ph = 0; ph < 4; ph++) {
            int fi = ph < 2 ? ph : ph + 1, reps = t[ph < 2 ? 2 : 5] + 1; float d = (float)t[fi] * (float)reps * ms; if (d == 0) continue; total += d;
            if (ns < 96) { for (int l = 0; l < 4; l++) seq[l][ns] = volts(P.lut[l * 12 + g] >> (6 - 2 * ph) & 3) * d; ns++; }
        }
    }
    for (int l = 0; l < 4; l++) { bool pos = false, neg = false; for (int i = 0; i < ns; i++) { imp[l] += seq[l][i]; if (seq[l][i] > 600) pos = true; if (seq[l][i] < -600) neg = true; } if (pos && neg) flash = true; }
    (void)imp; bool inv0 = ctl & 8; (void)inv0;
    // Ink moves toward black or white at a rate set by voltage x time, and slows as it gets there.
    float mul[4], add[4]; for (int l = 0; l < 4; l++) { float a = 1, b = 0; for (int i = 0; i < ns; i++) { float v = seq[l][i]; if (v == 0) continue; float k = expf(-fabsf(v) * INK_RATE), to = v > 0 ? 0.0f : 1.0f; a *= k; b = b * k + to * (1 - k); } mul[l] = a; add[l] = b; }
    for (int i = 0; i < 40000; i++) { int by = (P.tb ? (199 - i / 200) * 200 + i % 200 : i) >> 3, bt = 7 - (i & 7); int l = (P.ram[1][by] >> bt & 1) << 1 | (P.ram[0][by] >> bt & 1); if (mul[l] != 1) s_ink[i] = s_ink[i] * mul[l] + add[l]; }
    s_scans++; if (flash) { s_fulls++; } s_ink_dirty |= flash ? 2 : 1; s_ink_gen++; return (uint32_t)(total * 1000.0f) + 1500;
}
static uint32_t ram_pos(void) { uint32_t y = P.y; return (P.x < 25 && y < 200) ? y * 25u + P.x : 5000; }
static void panel_byte(bool dc, uint8_t v) {
    if (!(s_gpio[0].odr & 8)) return;                                             // level shifter off
    if (!dc) {
        P.cmd = v; P.n = 0;
        if (v == 0x12) { P.entry = 3; P.busy = true; pin_in(0, 1, true); event(EV_PANEL, cpu.cycles + US(1000)); }
        else if (v == 0x20) { s_act_ctl = P.ctl; uint32_t us = panel_run(P.ctl); P.busy = true; pin_in(0, 1, true); event(EV_PANEL, cpu.cycles + US(us)); }
        return;
    }
    uint32_t n = P.n++;
    switch (P.cmd) {
    case 0x01: if (n == 2) P.tb = v & 1; break; case 0x11: P.entry = v; break; case 0x22: P.ctl = v; break; case 0x10: P.sleep = v & 3; break; case 0x04: if (n < 3) P.src[n] = v; break;
    case 0x44: if (n == 0) P.x0 = v; else if (n == 1) P.x1 = v; break; case 0x45: if (n == 0) P.y0 = v; else if (n == 1) P.y0 |= (uint16_t)(v << 8); else if (n == 2) P.y1 = v; else if (n == 3) P.y1 |= (uint16_t)(v << 8); break;
    case 0x4E: P.x = v; break; case 0x4F: if (n == 0) P.y = v; else P.y = (uint16_t)((P.y & 0xFF) | v << 8); break;
    case 0x32: if (n < 153) P.lut[n] = v; break;
    case 0x24: case 0x26: { uint32_t o = ram_pos(); if (o < 5000) P.ram[P.cmd == 0x26][o] = v;
        bool xi = P.entry & 1, yi = P.entry & 2;                                   // window order follows the entry mode; the picture ends up the same way round
        if (P.x == P.x1) { P.x = P.x0; if (P.y == P.y1) P.y = P.y0; else P.y = (uint16_t)(yi ? P.y + 1 : P.y - 1); } else P.x = (uint16_t)(xi ? P.x + 1 : P.x - 1); break; }
    }
}

// ---------------------------------------------------------------- I2C devices: nPM1300 power chip and CS43131 DAC
static uint8_t s_npm[0x1000]; static int s_vbat = 3950; static bool s_vbus;
static void npm_irq(void) { bool on = s_npm[0x600] == 5 && (s_npm[0x16] & s_npm[0x18]); pin_in(2, 3, on); }
static void npm_write(uint32_t r, uint8_t v) {
    r &= 0xFFF;
    if (r == 0x17) s_npm[0x16] &= (uint8_t)~v; else if (r == 0x18) s_npm[0x18] |= v; else if (r == 0x19) s_npm[0x18] &= (uint8_t)~v;
    else if (r == 0x500 && v) { uint32_t raw = (uint32_t)s_vbat * 1023 / 5000; s_npm[0x511] = (uint8_t)(raw >> 2); s_npm[0x515] = (uint8_t)((s_npm[0x515] & 0x30) | (raw & 3)); s_npm[0x510] = s_vbus ? 0x0F : 4; uint32_t i = s_vbus ? 700 : 14; s_npm[0x518] = (uint8_t)(i >> 2); s_npm[0x51A] = (uint8_t)((i & 3) << 4); }
    else if (r == 0x502 && v) { uint32_t raw = (uint32_t)((394.67f - 27.0f) / 0.7926f); s_npm[0x513] = (uint8_t)(raw >> 2); s_npm[0x515] = (uint8_t)((s_npm[0x515] & 3) | (raw & 3) << 4); }
    else if (r == 1 && v) chip_logf("The firmware asked the power chip for a full reset"); else s_npm[r] = v;
    npm_irq();
}
static uint8_t npm_read(uint32_t r) { r &= 0xFFF; if (r == 0x207) return s_vbus; if (r == 0x205) return s_vbus ? 2 : 0; if (r == 0x334) return s_vbus ? 9 : 1; return s_npm[r]; }

static struct { uint8_t r[4096], st1; bool up, hp; } C;                          // DAC registers, folded: (page << 8 | register) & 0xFFF
#define CR(page, reg) C.r[((page) << 8 | (reg)) & 0xFFF]
static bool s_hp_in = true;
static void codec_int(void) { pin_in(1, 10, !(C.st1 & (uint8_t)~CR(0xF, 0x10) & 0x60)); }
static void codec_reset(bool held) { memset(&C, 0, sizeof C); C.up = !held; CR(2, 0) = 0xFE; CR(1, 0) = 0x43; CR(1, 1) = 0x11; CR(1, 2) = 0x31; CR(1, 6) = 6; CR(1, 0xB) = 1; CR(0xF, 0x10) = 0xFF; CR(0xF, 0x11) = 0xFF; CR(9, 1) = CR(9, 2) = 0x78; codec_int(); }
static uint32_t dac_rate(void) { static const uint32_t k[] = { 32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000 }; uint8_t c = CR(1, 0xB); return c < 9 ? k[c] : 44100; }
static void sai_update(void);
static void codec_write(uint32_t a, uint8_t v) {
    uint32_t p = a >> 16, r = a & 0xFF; uint8_t old = CR(p, r); CR(p, r) = v;
    if (p == 2 && r == 0) { if (old & 8 && !(v & 8)) C.st1 |= 0x10; if (old & 4 && !(v & 4)) C.st1 |= 4; sai_update(); }
    if (p == 0xD && r == 0 && (v & 0xC0) == 0xC0 && (old & 0xC0) != 0xC0) event(EV_HP, cpu.cycles + US(s_hp_in ? 500000 : 100));
    if ((p == 1 && r == 0xB) || p == 4) sai_update();
    codec_int();
}
static uint8_t codec_read(uint32_t a) { uint32_t p = a >> 16, r = a & 0xFF; if (p == 0xF && r == 0) { uint8_t v = C.st1; C.st1 = 0; codec_int(); return v; } if (p == 0xF) return r >= 0x10 ? CR(p, r) : 0; if (p == 0xD && r == 1) return s_hp_in ? 0x40 : 0x20; return CR(p, r); }

static struct { uint32_t cr1, cr2, isr, n; uint8_t dev; bool rd, on; uint32_t map; uint32_t got; uint8_t ctl; } B = { .isr = 1 };
static void i2c_next(void) { if (B.n) { B.isr |= B.rd ? 4u : 3u; return; } B.isr &= ~2u; if (B.cr2 & 1u << 25) { B.isr |= 0x21; B.isr &= ~0x8000u; B.on = false; } else B.isr |= B.cr2 & 1u << 24 ? 0x80 : 0x40; }
static void i2c_start(void) {
    B.cr2 &= ~0x2000u; B.dev = B.cr2 >> 1 & 0x7F; B.rd = B.cr2 >> 10 & 1; B.n = B.cr2 >> 16 & 0xFF; B.isr = 1; bool ok = B.dev == 0x6B || (B.dev == 0x30 && C.up);
    if (!ok) { B.isr |= 0x30; return; } B.isr |= 0x8000; B.on = true; if (!B.rd) { B.got = 0; B.map = 0; } i2c_next();
}
static void i2c_tx(uint8_t v) {
    if (!B.on || B.rd || !B.n) return; B.n--; uint32_t k = B.got++;
    if (B.dev == 0x6B) { if (k < 2) B.map = B.map << 8 | v; else npm_write(B.map++, v); }
    else { if (k < 3) B.map = B.map << 8 | v; else if (k == 3) B.ctl = v; else { codec_write(B.map, v); if (B.ctl & 1) B.map++; } }
    i2c_next();
}
static uint8_t i2c_rx(void) { if (!B.on || !B.rd || !B.n) return 0; B.n--; B.isr &= ~4u; uint8_t v; if (B.dev == 0x6B) v = npm_read(B.map++); else { v = codec_read(B.map); if (B.ctl & 1) B.map++; } i2c_next(); return v; }

// ---------------------------------------------------------------- SD card
#define CH (64u * 1024)
static uint8_t *s_card[8192]; static uint32_t s_card_sectors; static bool s_card_in;
static uint8_t *card_ptr(uint32_t lba, bool make) { uint32_t c = lba / (CH / 512); if (c >= 8192) return NULL; if (!s_card[c]) { if (!make) return NULL; s_card[c] = calloc(1, CH); } return s_card[c] + (lba % (CH / 512)) * 512; }
void card_read(uint32_t lba, uint8_t *d) { uint8_t *p = card_ptr(lba, false); if (p) memcpy(d, p, 512); else memset(d, 0, 512); }
void card_write(uint32_t lba, const uint8_t *s) { uint8_t *p = card_ptr(lba, true); if (p) memcpy(p, s, 512); }
void card_clear(uint32_t sectors) { for (int i = 0; i < 8192; i++) { free(s_card[i]); s_card[i] = NULL; } s_card_sectors = sectors; }
static struct { uint32_t r[36], sta, resp[4], lba, pos, len; uint8_t buf[65536 + 512]; bool app, rx, tx, multi; uint8_t state; uint32_t nrd, nwr; } S;
static uint32_t sd_dyn(void) { uint32_t s = S.sta & ~0xFF000u; uint32_t left = S.len - S.pos; if (S.rx) { if (left) { s |= 0x1000; if (left >= 32) s |= 0x8000; } else s |= 0x80000; } else s |= 0x80000; if (S.tx) { s |= left ? 0x1000 : 0; s |= 0x4000 | 0x40000; } else s |= 0x40000 | 0x4000; return s; }
static void sd_lines(void) { line(I_SDMMC1, (sd_dyn() & S.r[15]) != 0); }
static void sd_data_done(void) { S.sta |= 0x500; S.rx = S.tx = false; if (!S.multi) S.state = 4; sd_lines(); }
static void sd_flush(void) { for (uint32_t i = 0; i + 512 <= S.len; i += 512) card_write(S.lba + i / 512, S.buf + i); S.nwr += S.len / 512; }
static void sd_begin(void) {                                                      // a data command and the data path have met
    S.pos = 0; S.len = S.r[10] & 0x1FFFFFF; if (S.len > 65536) S.len = 65536; if (!S.len) return;
    if (S.r[20] & 1) { uint32_t a = S.r[22]; if (S.rx) for (uint32_t i = 0; i < S.len; i += 4) { uint32_t w; memcpy(&w, S.buf + i, 4); if (a - RAM_BASE_ < RAM_SIZE_ - 3) memcpy(chip_ram + (a + i - RAM_BASE_), &w, 4); else soc_write(a + i, w, 4); }
        else { for (uint32_t i = 0; i < S.len; i += 4) { uint32_t w = a - RAM_BASE_ < RAM_SIZE_ - 3 ? *(uint32_t *)(void *)(chip_ram + (a + i - RAM_BASE_)) : soc_read(a + i, 4); memcpy(S.buf + i, &w, 4); } sd_flush(); }
        cpu.stores++; S.pos = S.len; event(EV_SD, cpu.cycles + US(60 + S.len / 11)); }
}
static void bits(uint8_t *b, int hi, int lo, uint32_t v) { for (int i = lo; i <= hi; i++, v >>= 1) if (v & 1) b[15 - i / 8] |= (uint8_t)(1 << (i & 7)); }
static void sd_cmd(uint32_t c) {
    uint32_t i = c & 63, arg = S.r[2], wait = c >> 8 & 3; bool app = S.app && i != 55; S.app = false; S.r[4] = i; S.sta &= ~0xC5u;
    if (!s_card_in) { S.sta |= wait ? 4 : 0x80; sd_lines(); return; }
    uint32_t st = (uint32_t)S.state << 9 | 0x100 | (app ? 0x20 : 0); uint8_t q[16] = { 0 }; bool ok = true;
    uint32_t sect = S.r[10] / 512; if (sect > 128) sect = 128;
    if (app) switch (i) {
        case 41: S.resp[0] = 0xC0FF8000u; S.state = 1; goto out; case 6: case 42: break;
        case 13: memset(S.buf, 0, 64); S.buf[0] = 0x80; S.buf[8] = 4; S.buf[10] = 0x90; S.rx = true; S.multi = false; sd_begin(); break;
        case 51: { static const uint8_t scr[8] = { 2, 0x35, 0x80, 0, 0, 0, 0, 0 }; memcpy(S.buf, scr, 8); S.rx = true; S.multi = false; sd_begin(); break; }
        default: ok = false; }
    else switch (i) {
        case 0: S.state = 0; S.rx = S.tx = false; S.sta |= 0x80; sd_lines(); return; case 8: S.resp[0] = arg & 0xFFF; goto out; case 55: S.app = true; st |= 0x20; break;
        case 2: case 10: bits(q, 127, 120, 0x03); bits(q, 119, 104, 0x5344); bits(q, 103, 96, 'P'); bits(q, 95, 88, 'A'); bits(q, 87, 80, 'P'); bits(q, 79, 72, 'E'); bits(q, 71, 64, 'R'); bits(q, 63, 56, 0x10); bits(q, 55, 24, 0x20261225); bits(q, 19, 8, 0x1AC); q[15] = 1; goto r2;
        case 9: bits(q, 127, 126, 1); bits(q, 119, 112, 0x0E); bits(q, 103, 96, 0x32); bits(q, 95, 84, 0x5B5); bits(q, 83, 80, 9); bits(q, 69, 48, s_card_sectors / 1024 - 1); bits(q, 46, 46, 1); bits(q, 45, 39, 127); bits(q, 28, 26, 2); bits(q, 25, 22, 9); q[15] |= 1;
        r2: for (int k = 0; k < 4; k++) S.resp[k] = (uint32_t)q[4 * k] << 24 | (uint32_t)q[4 * k + 1] << 16 | (uint32_t)q[4 * k + 2] << 8 | q[4 * k + 3]; if (i == 2) S.state = 2; goto out;
        case 3: S.resp[0] = 0x12340000u | st; S.state = 3; goto out; case 7: S.state = arg >> 16 == 0x1234 ? 4 : 3; break; case 13: case 16: case 23: case 32: case 33: case 38: break;
        case 6: memset(S.buf, 0, 64); S.buf[1] = 100; S.buf[13] = 2; S.buf[16] = arg & 1; S.rx = true; S.multi = false; sd_begin(); break;
        case 17: case 18: if (S.state != 4) { ok = false; break; } S.lba = arg; if (arg >= s_card_sectors) { st |= 0x80000000u; break; } for (uint32_t k = 0; k < sect; k++) card_read(arg + k, S.buf + 512 * k); S.nrd += sect; S.rx = true; S.tx = false; S.multi = i == 18; if (S.multi) S.state = 5; sd_begin(); break;
        case 24: case 25: if (S.state != 4) { ok = false; break; } S.lba = arg; S.tx = true; S.rx = false; S.multi = i == 25; if (S.multi) S.state = 6; sd_begin(); break;
        case 12: S.state = 4; S.rx = S.tx = false; S.multi = false; break;
        default: ok = false; }
    if (!ok) { S.sta |= wait ? 4 : 0x80; sd_lines(); return; } S.resp[0] = st;
out: S.sta |= wait ? 0x40 : 0x80; sd_lines();
}
static uint32_t sd_fifo_read(void) { uint32_t w = 0; if (S.rx && S.pos < S.len) { memcpy(&w, S.buf + S.pos, 4); S.pos += 4; if (S.pos >= S.len) sd_data_done(); } return w; }
static void sd_fifo_write(uint32_t v) { if (S.tx && S.pos < S.len) { memcpy(S.buf + S.pos, &v, 4); S.pos += 4; if (S.pos >= S.len) { sd_flush(); sd_data_done(); } } }

// ---------------------------------------------------------------- DMA, SPI and the audio stream
static struct { uint32_t lbar, csr, ccr, tr1, tr2, br1, sar, dar, llr; } s_dma[16];
static struct { uint32_t cr1, cr2, cfg1, cfg2, ier, sr, n; } s_spi; static uint32_t s_sai_cr1, s_sai_imr;
#define AUDIO_N 16384u
static int32_t s_audio[AUDIO_N][2]; static uint32_t s_aw, s_ar, s_audio_rate; static uint64_t s_audio_frames;
static void dma_lines(int c) { line(I_DMA0 + c, (s_dma[c].csr & s_dma[c].ccr & 0x7F00) != 0); }
static void spi_lines(void) { line(I_SPI1, (s_spi.sr & s_spi.ier & 0x3FF) != 0); }
static void spi_tx(uint8_t v) { if (!(s_spi.cr1 & 1)) return; if (!(s_gpio[0].odr & 16)) panel_byte(s_gpio[0].odr >> 6 & 1, v); s_spi.n++; if ((s_spi.cr2 & 0xFFFF) && s_spi.n >= (s_spi.cr2 & 0xFFFF)) { s_spi.sr |= 0x1008; spi_lines(); } }
static bool dma_reload(int c) {                                                   // next linked-list node, if any
    uint32_t l = s_dma[c].llr; if (!(l & 0xFFFF0000u)) return false; uint32_t a = (s_dma[c].lbar & 0xFFFF0000u) | (l & 0xFFFC);
    if (l & 1u << 31) { s_dma[c].tr1 = soc_read(a, 4); a += 4; } if (l & 1u << 30) { s_dma[c].tr2 = soc_read(a, 4); a += 4; } if (l & 1u << 29) { s_dma[c].br1 = soc_read(a, 4); a += 4; }
    if (l & 1u << 28) { s_dma[c].sar = soc_read(a, 4); a += 4; } if (l & 1u << 27) { s_dma[c].dar = soc_read(a, 4); a += 4; } if (l & 1u << 16) s_dma[c].llr = soc_read(a, 4); return true;
}
static uint32_t s_sai_len;
static bool sai_running(void) { return (s_sai_cr1 & 0x30000) == 0x30000 && C.up && !(CR(2, 0) & 0x48) && s_dma[0].ccr & 1; }
static void sai_update(void) { if (sai_running()) { if (s_ev[EV_SAI] == ~0ull) { s_sai_len = s_dma[0].br1 & 0xFFFF; event(EV_SAI, cpu.cycles + US(300)); } } else s_ev[EV_SAI] = ~0ull; }
static void sai_step(void) {                                                      // 32 frames at a time, at the DAC's own rate
    if (!sai_running()) { s_ev[EV_SAI] = ~0ull; return; }
    uint32_t left = s_dma[0].br1 & 0xFFFF, rate = dac_rate(); s_audio_rate = rate; bool on = !(CR(2, 0) & 0x10);
    for (int i = 0; i < 32 && left >= 8; i++) { int32_t f[2]; for (int k = 0; k < 2; k++) { uint32_t a = s_dma[0].sar; f[k] = a - RAM_BASE_ < RAM_SIZE_ - 3 ? *(int32_t *)(void *)(chip_ram + (a - RAM_BASE_)) : 0; s_dma[0].sar += 4; } left -= 8; s_audio[s_aw & (AUDIO_N - 1)][0] = on ? f[0] : 0; s_audio[s_aw & (AUDIO_N - 1)][1] = on ? f[1] : 0; s_aw++; s_audio_frames++; }
    s_dma[0].br1 = (s_dma[0].br1 & 0xFFFF0000u) | left; if (left == s_sai_len / 2) s_dma[0].csr |= 0x200;
    if (left == 0) { s_dma[0].csr |= 0x100; if (!dma_reload(0)) { s_dma[0].ccr &= ~1u; s_dma[0].csr |= 1; } else s_sai_len = s_dma[0].br1 & 0xFFFF; }
    dma_lines(0); cpu.stores++; event(EV_SAI, s_ev[EV_SAI] + 32ull * 160000000u / rate);
}
static void dma_start(int c) {
    if (s_dma[c].dar == 0x40015420u || c == 0) { sai_update(); return; }
    uint32_t n = s_dma[c].br1 & 0xFFFF, a = s_dma[c].sar; if (!n && dma_reload(c)) { n = s_dma[c].br1 & 0xFFFF; a = s_dma[c].sar; } s_dma[c].csr &= ~1u;
    if (s_dma[c].dar == 0x40013020u) { if (!(s_spi.cr1 & 1) || !(s_spi.cfg1 & 0x8000)) return; s_dma[c].ccr |= 1u << 30; for (uint32_t i = 0; i < n; i++) spi_tx((uint8_t)soc_read(a + i, 1)); event(EV_DMA1, cpu.cycles + US(5 + n * 8 / 20)); s_spi.sr &= ~8u; spi_lines(); }
    else { uint32_t w = 1u << (s_dma[c].tr1 & 3), d = s_dma[c].dar; bool si = s_dma[c].tr1 & 8, di = s_dma[c].tr1 & 1u << 19; for (uint32_t i = 0; i < n; i += w) { soc_write(d, soc_read(a, (int)w), (int)w); if (si) a += w; if (di) d += w; } s_dma[c].br1 &= 0xFFFF0000u; s_dma[c].ccr &= ~1u; s_dma[c].csr |= 0x301; dma_lines(c); }
}

// ---------------------------------------------------------------- clocks, timers
static void clocks(void) {
    uint32_t cfg = *plain(0x46020C1C), sw = cfg & 3, d = *plain(0x46020C34), m = (*plain(0x46020C28) >> 8 & 15) + 1, sys = 4000000;
    if (sw == 1) sys = 16000000; else if (sw == 3) sys = (uint32_t)(16000000ull / m * ((d & 0x1FF) + 1) / ((d >> 24 & 0x7F) + 1)); uint32_t h = *plain(0x46020C20) & 15; s_sysclk = sys; s_hclk = h < 8 ? sys : sys >> (uint8_t[]){ 1, 2, 3, 4, 6, 7, 8, 9 }[h & 7]; if (s_hclk < 100000) s_hclk = 100000;
    int c = (int)(CPI * 160000000ull / s_hclk); cpu_cpi = c < 1 ? 1 : c;
}
static uint64_t st_ticks(uint64_t n) { return n * 160000000ull / s_hclk; }
static void systick_arm(void) { if (s_stcsr & 1 && s_stload) { s_stat = cpu.cycles; event(EV_SYSTICK, cpu.cycles + st_ticks(s_stload + 1)); } else s_ev[EV_SYSTICK] = ~0ull; }
static struct { uint32_t cr1, dier, sr, psc, arr, cnt; uint64_t at; } T2 = { .arr = 0xFFFFFFFF };
static uint64_t t2_tick(void) { return ((uint64_t)T2.psc + 1) * 160000000ull / s_hclk; }
static uint32_t t2_cnt(void) { if (!(T2.cr1 & 1)) return T2.cnt; return T2.cnt + (uint32_t)((cpu.cycles - T2.at) / t2_tick()); }
static void t2_arm(void) { T2.cnt = t2_cnt(); T2.at = cpu.cycles; if (T2.cr1 & 1) event(EV_TIM2, cpu.cycles + ((uint64_t)(T2.arr - T2.cnt) + 1) * t2_tick()); else s_ev[EV_TIM2] = ~0ull; }
static struct { uint32_t cr, wut, sr, icsr, prer, wpr; int64_t base; } K = { .icsr = 7, .prer = 0x7F00FF, .wut = 0xFFFF };
static int64_t rtc_s250(void) { return K.base + (int64_t)(cpu.cycles / 640000u); }                                // 1/250 s
static uint32_t bcd(uint32_t v) { return v / 10 << 4 | v % 10; }
static void rtc_arm(void) { if (!(K.cr & 0x400)) { s_ev[EV_RTC] = ~0ull; return; } uint32_t sel = K.cr & 7, div = sel == 0 ? 16 : sel == 1 ? 8 : sel == 2 ? 4 : sel == 3 ? 2 : 32000; event(EV_RTC, cpu.cycles + (uint64_t)((K.wut & 0xFFFF) + 1) * div * 5000u); }

void soc_sync(void) {
    uint64_t now = cpu.cycles; cpu_until = ~0ull;
    if (s_ev[EV_SYSTICK] <= now) { if (!(cpu.wfi && s_scr & 4)) { if (s_stcsr & 2) { s_syspend |= 1u << 15; cpu_irq_check = true; } s_stcsr |= 0x10000; } uint64_t p = st_ticks(s_stload + 1); s_stat = s_ev[EV_SYSTICK]; s_ev[EV_SYSTICK] += p; if (s_ev[EV_SYSTICK] <= now) { s_stat = now; s_ev[EV_SYSTICK] = now + p; } }
    if (s_ev[EV_TIM2] <= now) { T2.sr |= 1; T2.cnt = 0; T2.at = now; event(EV_TIM2, now + ((uint64_t)T2.arr + 1) * t2_tick()); line(I_TIM2, T2.dier & 1); }
    if (s_ev[EV_PANEL] <= now) { s_ev[EV_PANEL] = ~0ull; P.busy = false; pin_in(0, 1, false); }
    while (s_ev[EV_SAI] <= now) sai_step();
    if (s_ev[EV_DMA1] <= now) { s_ev[EV_DMA1] = ~0ull; s_dma[1].br1 &= 0xFFFF0000u; s_dma[1].ccr &= ~0x40000001u; s_dma[1].csr |= 0x301; dma_lines(1); s_spi.sr |= 0x1008; spi_lines(); }
    if (s_ev[EV_SD] <= now) { s_ev[EV_SD] = ~0ull; sd_data_done(); }
    if (s_ev[EV_RTC] <= now) { K.sr |= 4; line(I_RTC, K.cr & 0x4000); rtc_arm(); }
    if (s_ev[EV_HP] <= now) { s_ev[EV_HP] = ~0ull; C.st1 |= s_hp_in ? 0x40 : 0x20; codec_int(); }
    cpu.stores++; for (int i = 0; i < EV_COUNT; i++) if (s_ev[i] < cpu_until) cpu_until = s_ev[i];
}

// ---------------------------------------------------------------- resets, flash
static int s_reset_req; static uint32_t s_flash_sr, s_flash_cr = 0xC0000000u, s_optr = 0x1FEFF8AAu, s_opt_next; static uint8_t s_flash_key, s_opt_key; static uint32_t s_rcc_csr = 0x0C000000u;
static void core_reset(uint32_t why) {
    memset(s_en, 0, sizeof s_en); memset(s_pend, 0, sizeof s_pend); memset(s_lvl, 0, sizeof s_lvl); memset(s_act, 0, sizeof s_act); s_syspend = s_sysact = 0; s_stcsr = s_stload = 0; s_shcsr = s_cfsr = s_hfsr = 0; s_scr = 0; memset(s_ipr, 0, sizeof s_ipr); memset(s_shpr, 0, sizeof s_shpr);
    uint32_t rtcen = *plain(0x46020CF0); memset(s_misc, 0, sizeof s_misc); *plain(0x46020CF0) = rtcen; *plain(0x46020C00) = 5; *plain(0x46020C34) = 0x01010280;
    memset(s_dma, 0, sizeof s_dma); memset(&s_spi, 0, sizeof s_spi); s_sai_cr1 = s_sai_imr = 0; memset(&T2, 0, sizeof T2); T2.arr = 0xFFFFFFFF; B.isr = 1; B.on = false; B.cr1 = B.cr2 = 0; memset(S.r, 0, sizeof S.r); S.sta = 0; S.rx = S.tx = S.app = false;
    uint32_t e0 = s_gpio[0].ext, e1 = s_gpio[1].ext, e2 = s_gpio[2].ext, e3 = s_gpio[3].ext; memset(s_gpio, 0, sizeof s_gpio); for (int i = 0; i < 8; i++) s_gpio[i].mode = 0xFFFFFFFF; s_gpio[0].ext = e0; s_gpio[1].ext = e1; s_gpio[2].ext = e2; s_gpio[3].ext = e3;
    s_rtsr = s_ftsr = s_rpr = s_fpr = s_imr = 0; memset(s_exticr, 0, sizeof s_exticr); s_flash_cr = 0xC0000000u; s_flash_sr = 0; s_rcc_csr |= why; for (int i = 0; i < EV_COUNT; i++) s_ev[i] = ~0ull; if (K.cr & 0x400) rtc_arm();
    codec_reset(true); panel_reset(); clocks(); s_locked = false; cpu_reset(FLASH_BASE_); cpu_irq_check = false; cpu_until = cpu.cycles;
}
static void swap_banks(void) { static uint8_t t[4096]; for (uint32_t i = 0; i < FLASH_SIZE_ / 2; i += 4096) { memcpy(t, chip_flash + i, 4096); memcpy(chip_flash + i, chip_flash + i + FLASH_SIZE_ / 2, 4096); memcpy(chip_flash + i + FLASH_SIZE_ / 2, t, 4096); } cpu_code_changed(FLASH_BASE_, FLASH_SIZE_); }
static void flash_erase(uint32_t bank, uint32_t page) { if (s_optr >> 20 & 1) bank ^= 1; uint32_t o = bank * FLASH_SIZE_ / 2 + page * 8192; if (o >= FLASH_SIZE_) return; memset(chip_flash + o, 0xFF, 8192); cpu_code_changed(FLASH_BASE_ + o, 8192); }

// ---------------------------------------------------------------- the bus
static uint32_t scs_read(uint32_t a) {
    uint32_t o = a & 0xFFF;
    if (o >= 0x100 && o < 0x120) return s_en[(o & 0x1F) >> 2 & 3]; if (o >= 0x180 && o < 0x1A0) return s_en[(o & 0x1F) >> 2 & 3]; if ((o >= 0x200 && o < 0x220) || (o >= 0x280 && o < 0x2A0)) { uint32_t w = (o & 0x1F) >> 2 & 3; return s_pend[w] | (s_lvl[w] & ~s_act[w]); } if (o >= 0x300 && o < 0x320) return s_act[(o & 0x1F) >> 2 & 3];
    if (o >= 0x400 && o < 0x480) { uint32_t v; memcpy(&v, s_ipr + ((o - 0x400) & ~3u), 4); return v; }
    switch (o) {
    case 0x010: { uint32_t v = s_stcsr; s_stcsr &= ~0x10000u; return v; } case 0x014: return s_stload; case 0x018: { if (!(s_stcsr & 1) || !s_stload) return 0; uint64_t e = (cpu.cycles - s_stat) * s_hclk / 160000000ull; return e >= s_stload ? 0 : s_stload - (uint32_t)e; } case 0x01C: return 0x4000270F;
    case 0xD00: return 0x410FD214; case 0xD04: return cpu.ipsr | (s_syspend >> 15 & 1) << 26 | (s_syspend >> 14 & 1) << 28; case 0xD08: return cpu_vtor; case 0xD0C: return 0xFA050000u | (s_aircr & 0x700); case 0xD10: return s_scr; case 0xD14: return s_ccr; case 0xD18: case 0xD1C: case 0xD20: { uint32_t v; memcpy(&v, s_shpr + 4 + (o - 0xD18), 4); return v; }
    case 0xD24: return s_shcsr; case 0xD28: return s_cfsr; case 0xD2C: return s_hfsr; case 0xD38: return s_bfar; case 0xD88: return s_cpacr; case 0xD90: return 0; case 0xD40: return 0x30; case 0xD44: return 0x210; case 0xF40: return 0x10110021; case 0xF44: return 0x11000011; case 0xF48: return 0x40; case 0xF34: return 0xC0000000u;
    } return *plain(a);
}
static void scs_write(uint32_t a, uint32_t v) {
    uint32_t o = a & 0xFFF, w = (o & 0x1F) >> 2 & 3; cpu_irq_check = true;
    if (o >= 0x100 && o < 0x120) { s_en[w] |= v; return; } if (o >= 0x180 && o < 0x1A0) { s_en[w] &= ~v; return; } if (o >= 0x200 && o < 0x220) { s_pend[w] |= v; return; } if (o >= 0x280 && o < 0x2A0) { s_pend[w] &= ~v; return; }
    switch (o) {
    case 0x010: { bool was = s_stcsr & 1; s_stcsr = (s_stcsr & 0x10000) | (v & 7); if ((v & 1) != was) systick_arm(); break; } case 0x014: s_stload = v & 0xFFFFFF; systick_arm(); break; case 0x018: systick_arm(); break;
    case 0xD04: if (v & 1u << 28) s_syspend |= 1u << 14; if (v & 1u << 27) s_syspend &= ~(1u << 14); if (v & 1u << 26) s_syspend |= 1u << 15; if (v & 1u << 25) s_syspend &= ~(1u << 15); if (v & 1u << 31) s_syspend |= 4; break;
    case 0xD08: cpu_vtor = v & ~0x7Fu; break; case 0xD0C: if (v >> 16 == 0x5FA) { s_aircr = v & 0xFFFF; if (v & 4) { s_reset_req = 1; cpu.halted = true; } } break; case 0xD10: s_scr = v; break; case 0xD14: s_ccr = v; break; case 0xD18: case 0xD1C: case 0xD20: memcpy(s_shpr + 4 + (o - 0xD18), &v, 4); break;
    case 0xD24: s_shcsr = v; break; case 0xD28: s_cfsr &= ~v; break; case 0xD2C: s_hfsr &= ~v; break; case 0xD88: s_cpacr = v; break; case 0xF00: s_pend[(v & 0x7F) >> 5] |= 1u << (v & 31); break; default: *plain(a) = v;
    }
}

static uint32_t reg_read(uint32_t a) {
    uint32_t b = a & ~0x3FFu, o = a & 0x3FF;
    if (a >= 0x42020000u && a < 0x42022000u) { int p = (int)(a >> 10 & 7); switch (o) { case 0: return s_gpio[p].mode; case 0x10: return gpio_idr(p); case 0x14: return s_gpio[p].odr; case 0x18: case 0x28: return 0; } return s_gpio[p].r[o >> 2 & 15]; }
    if (a >= 0x40020000u && a < 0x40021000u) { if (a < 0x40020050u) { uint32_t m = 0; if (o == 0xC) for (int i = 0; i < 16; i++) m |= (uint32_t)((s_dma[i].csr & s_dma[i].ccr & 0x7F00) != 0) << i; return m; } int c = (int)((a - 0x40020050u) >> 7) & 15; switch ((a - 0x40020050u) & 0x7F) { case 0: return s_dma[c].lbar; case 0x10: return s_dma[c].csr | (s_dma[c].ccr & 1 ? 0 : 1); case 0x14: return s_dma[c].ccr; case 0x40: return s_dma[c].tr1; case 0x44: return s_dma[c].tr2; case 0x48: return s_dma[c].br1; case 0x4C: return s_dma[c].sar; case 0x50: return s_dma[c].dar; case 0x7C: return s_dma[c].llr; } return 0; }
    switch (b) {
    case 0x40000000: switch (o) { case 0: return T2.cr1; case 0x0C: return T2.dier; case 0x10: return T2.sr; case 0x24: return t2_cnt(); case 0x28: return T2.psc; case 0x2C: return T2.arr; } break;
    case 0x40005400: switch (o) { case 0: return B.cr1; case 4: return B.cr2; case 0x18: return B.isr; case 0x24: return i2c_rx(); } break;
    case 0x40013000: switch (o) { case 0: return s_spi.cr1; case 4: return s_spi.cr2; case 8: return s_spi.cfg1; case 0xC: return s_spi.cfg2; case 0x10: return s_spi.ier; case 0x14: return s_spi.sr | (s_spi.cr1 & 1 ? 2 : 0) | 0x1000; case 0x20: case 0x30: return 0; } break;
    case 0x40015400: if (o == 4) return s_sai_cr1; if (o == 0x14) return s_sai_imr; if (o == 0x18) return s_dma[0].ccr & 1 || s_sai_cr1 & 0x10000 ? 0x30008 : 8; break;
    case 0x40022000: switch (o) { case 0x20: return s_flash_sr; case 0x28: return s_flash_cr; case 0x40: return s_optr; case 0x24: return 0; } break;
    case 0x40030400: if (o == 4) return 0; break;
    case 0x46007800: { int64_t t = rtc_s250(); int64_t s = t / 250; if (o != 0 && o != 4 && o != 8) cpu.stores += 0; switch (o) { case 0: return bcd((uint32_t)(s % 60)) | bcd((uint32_t)(s / 60 % 60)) << 8 | bcd((uint32_t)(s / 3600 % 24)) << 16; case 4: return bcd((uint32_t)(s / 86400 % 28) + 1) | 0x260000u | 1u << 13 | 1u << 8; case 8: return 249 - (uint32_t)(t % 250); case 0xC: return (K.icsr & 0x80) | (K.icsr & 0x80 ? 0x40 : 0) | 0x37; case 0x10: return K.prer; case 0x14: return K.wut; case 0x18: return K.cr; case 0x50: return K.sr; case 0x54: return K.sr & (K.cr >> 12 & 4); } break; }
    case 0x46020800: { uint32_t v = *plain(a); if (o == 0x0C) return v | 0x8000 | (v & 0x40000 ? 0x4000 : 0); if (o == 0x3C) return (*plain(0x4602080C) & 0x30000) | 0x8000 | v; if (o == 0x40) return 0xFFFFFFFF; return v; }
    case 0x46020C00: { uint32_t v = *plain(a); if (o == 0) { v &= ~(0x02000000u | 0x08000000u | 0x20000000u | 0x20000u | 0x2000u | 0x400u | 0x24u); return v | (v & 0x15000000u) << 1 | (v & 0x10000) << 1 | (v & 0x1000) << 1 | (v & 0x100) << 2 | (v & 1) << 2 | (v & 0x10) << 1; } if (o == 0x1C) return (v & ~0xCu) | (v & 3) << 2; if (o == 0xF0) return (v & ~0x08000802u) | (v & 1) << 1 | (v & 0x04000000u) << 1 | (v & 0x80) << 4; if (o == 0xF4) return s_rcc_csr; return v; }
    case 0x46022000: switch (o) { case 0: return s_rtsr; case 4: return s_ftsr; case 0xC: return s_rpr; case 0x10: return s_fpr; case 0x60: case 0x64: case 0x68: case 0x6C: return s_exticr[(o - 0x60) >> 2]; case 0x80: return s_imr; } break;
    case 0x420C8000: if (o >= 0x80 && o < 0xC0) return sd_fifo_read(); if (o == 0x34) return sd_dyn(); if (o >= 0x14 && o < 0x24) return S.resp[(o - 0x14) >> 2]; if (o == 0x30) return S.len - S.pos; if (o < 0x90) return S.r[o >> 2]; break;
    case 0x420C0800: if (o == 4) return 1; if (o == 8) { static uint32_t x = 0x12345678; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; } break;
    case 0x42040000: if (o == 0x10) return 0x80000000u; break;
    } return *plain(a);
}
static void reg_write(uint32_t a, uint32_t v) {
    uint32_t b = a & ~0x3FFu, o = a & 0x3FF;
    if (a >= 0x42020000u && a < 0x42022000u) { int p = (int)(a >> 10 & 7); switch (o) { case 0: s_gpio[p].mode = v; return; case 0x14: gpio_out(p, v & 0xFFFF); return; case 0x18: gpio_out(p, (s_gpio[p].odr & ~(v >> 16)) | (v & 0xFFFF)); return; case 0x28: gpio_out(p, s_gpio[p].odr & ~v); return; } s_gpio[p].r[o >> 2 & 15] = v; return; }
    if (a >= 0x40020000u && a < 0x40021000u) { if (a < 0x40020050u) return; int c = (int)((a - 0x40020050u) >> 7) & 15; switch ((a - 0x40020050u) & 0x7F) { case 0: s_dma[c].lbar = v; break; case 0x0C: s_dma[c].csr &= ~(v & 0x7F00); dma_lines(c); break; case 0x14: { bool was = s_dma[c].ccr & 1; if (v & 2) { s_dma[c].csr = 1; s_dma[c].ccr = v & ~7u; s_dma[c].br1 = 0; dma_lines(c); if (c == 0) sai_update(); break; } if (v & 4) s_dma[c].csr |= 0x2000; s_dma[c].ccr = v; if (v & 1 && !was) dma_start(c); dma_lines(c); break; } case 0x40: s_dma[c].tr1 = v; break; case 0x44: s_dma[c].tr2 = v; break; case 0x48: s_dma[c].br1 = v; break; case 0x4C: s_dma[c].sar = v; break; case 0x50: s_dma[c].dar = v; break; case 0x7C: s_dma[c].llr = v; break; } return; }
    switch (b) {
    case 0x40000000: T2.cnt = t2_cnt(); T2.at = cpu.cycles; switch (o) { case 0: T2.cr1 = v; break; case 0x0C: T2.dier = v; break; case 0x10: T2.sr &= v; break; case 0x14: if (v & 1) { T2.cnt = 0; T2.sr |= 1; } break; case 0x24: T2.cnt = v; break; case 0x28: T2.psc = v; break; case 0x2C: T2.arr = v; break; default: return; } line(I_TIM2, T2.sr & T2.dier & 1); t2_arm(); return;
    case 0x40005400: switch (o) { case 0: if (!(v & 1)) { B.isr = 1; B.on = false; } B.cr1 = v; return; case 4: B.cr2 = v; if (v & 0x4000 && B.on && !(v & 0x2000)) { B.on = false; B.isr = (B.isr | 0x20) & ~0x8000u; B.cr2 &= ~0x4000u; } if (v & 0x2000) i2c_start(); else if (B.on && !B.n && B.isr & 0x80) { B.n = v >> 16 & 0xFF; B.isr &= ~0x80u; i2c_next(); } return; case 0x18: if (v & 1) B.isr |= 1; return; case 0x1C: B.isr &= ~(v & 0x3F38); return; case 0x28: B.isr &= ~3u; i2c_tx((uint8_t)v); if (!B.n) B.isr |= 1; return; } break;
    case 0x40013000: switch (o) { case 0: { bool was = s_spi.cr1 & 1; s_spi.cr1 = v & ~0x400u; if (!(v & 1)) { s_spi.n = 0; s_spi.sr &= ~8u; } else if (!was) s_spi.n = 0; if (v & 0x400) s_spi.sr |= 0x800; spi_lines(); if (v & 0x200 && s_dma[1].ccr & 1 && !(s_dma[1].ccr >> 30) && s_dma[1].dar == 0x40013020u) dma_start(1); return; } case 4: s_spi.cr2 = v; return; case 8: s_spi.cfg1 = v; return; case 0xC: s_spi.cfg2 = v; return; case 0x10: s_spi.ier = v; spi_lines(); return; case 0x18: s_spi.sr &= ~(v & 0xFF8); spi_lines(); return; case 0x20: spi_tx((uint8_t)v); return; } break;
    case 0x40015400: if (o == 4) { s_sai_cr1 = v; sai_update(); return; } if (o == 0x14) { s_sai_imr = v; return; } break;
    case 0x40022000: switch (o) {
        case 8: if (v == 0x45670123) s_flash_key = 1; else if (v == 0xCDEF89AB && s_flash_key == 1) { s_flash_cr &= ~0x80000000u; s_flash_key = 0; } return; case 0x10: if (v == 0x08192A3B) s_opt_key = 1; else if (v == 0x4C5D6E7F && s_opt_key == 1) { s_flash_cr &= ~0x40000000u; s_opt_next = s_optr; s_opt_key = 0; } return;
        case 0x20: s_flash_sr &= ~(v & 0xFFFF); return; case 0x40: s_opt_next = v; return;
        case 0x28: { if (s_flash_cr & 0x80000000u) v |= 0x80000000u; s_flash_cr = (s_flash_cr & 0x80000000u) ? s_flash_cr : (v & ~0x30000u); if (s_flash_cr & 0x80000000u) return; if (v & 0x10000) { if (v & 2) flash_erase(v >> 11 & 1, v >> 3 & 0x7F); if (v & 4) for (uint32_t i = 0; i < 64; i++) flash_erase(0, i); if (v & 0x8000) for (uint32_t i = 0; i < 64; i++) flash_erase(1, i); s_flash_sr |= 1; } if (v & 0x20000) { s_flash_sr |= 1; } if (v & 0x08000000 && !(v & 0x40000000)) { s_reset_req = 2; cpu.halted = true; } return; } } break;
    case 0x46007800: switch (o) { case 0: { uint32_t s = (v & 15) + (v >> 4 & 7) * 10 + ((v >> 8 & 15) + (v >> 12 & 7) * 10) * 60 + ((v >> 16 & 15) + (v >> 20 & 3) * 10) * 3600; K.base = (int64_t)s * 250 - (int64_t)(cpu.cycles / 640000u); return; } case 0xC: K.icsr = v; return; case 0x10: K.prer = v; return; case 0x14: K.wut = v; return; case 0x18: { bool was = K.cr & 0x400; K.cr = v; if (!(v & 0x400) || !was) rtc_arm(); line(I_RTC, K.sr & 4 && v & 0x4000); return; } case 0x5C: K.sr &= ~v; line(I_RTC, K.sr & 4 && K.cr & 0x4000); return; } break;
    case 0x46020C00: *plain(a) = v; if (o == 0xF4 && v & 0x800000) s_rcc_csr = 0; if (o == 0x1C || o == 0x20 || o == 0x34 || o == 0x28 || o == 0) { uint32_t cnt = t2_cnt(); clocks(); T2.cnt = cnt; T2.at = cpu.cycles; if (T2.cr1 & 1) t2_arm(); if (s_stcsr & 1) systick_arm(); } if (o == 0x6C + 0 && 0) {} return;
    case 0x46022000: switch (o) { case 0: s_rtsr = v; return; case 4: s_ftsr = v; return; case 8: s_rpr |= v; break; case 0xC: s_rpr &= ~v; break; case 0x10: s_fpr &= ~v; break; case 0x60: case 0x64: case 0x68: case 0x6C: s_exticr[(o - 0x60) >> 2] = v; return; case 0x80: s_imr = v; break; default: *plain(a) = v; return; } exti_lines(); return;
    case 0x420C8000: if (o >= 0x80 && o < 0xC0) { sd_fifo_write(v); return; } if (o == 0x38) { S.sta &= ~v; sd_lines(); return; } if (o < 0x90) S.r[o >> 2] = v; if (o == 0xC && v & 0x1000) { S.r[3] &= ~0x1000u; sd_cmd(v); } if (o == 0x2C && v & 1 && (S.rx || S.tx) && S.pos == 0 && !S.len) sd_begin(); if (o == 0x3C) sd_lines(); return;
    } *plain(a) = v;
}

static uint32_t uid(uint32_t a) { if (a == 0x0BFA0700u) return 0x00500041; if (a == 0x0BFA0704u) return 0x33335113; if (a == 0x0BFA0708u) return 0x20363458; if ((a & ~3u) == 0x0BFA07A0u) return 0xFFFF0400u; return 0xFFFFFFFFu; }
uint32_t soc_read(uint32_t a, int size) {
    uint32_t v;
    if (a - 0x28000000u < sizeof s_sram4) { v = 0; memcpy(&v, s_sram4 + (a - 0x28000000u), (size_t)size); return v; }
    if (a - FLASH_BASE_ < FLASH_SIZE_) { v = 0; memcpy(&v, chip_flash + (a - FLASH_BASE_), (size_t)size); return v; } if (a - RAM_BASE_ < RAM_SIZE_) { v = 0; memcpy(&v, chip_ram + (a - RAM_BASE_), (size_t)size); return v; }
    if (a - 0x0A000000u < RAM_SIZE_) { v = 0; memcpy(&v, chip_ram + (a - 0x0A000000u), (size_t)size); return v; }
    if (a - 0x40036400u < sizeof s_bkp) { v = 0; memcpy(&v, s_bkp + (a - 0x40036400u), (size_t)size); return v; }
    if (a >= 0x40000000u && a < 0x60000000u) { if (a >= 0x50000000u) a -= 0x10000000u; v = reg_read(a & ~3u); }
    else if (a >= 0xE000E000u && a < 0xE000F000u) v = scs_read(a & ~3u); else if (a >= 0xE0000000u && a < 0xE0100000u) v = a == 0xE0001004u ? (uint32_t)(cpu.cycles * s_hclk / 160000000ull) : (a & ~3u) == 0xE0044000u ? 0x30016482 : *plain(a & ~3u);
    else if (a - 0x0BF90000u < 0x20000u) v = uid(a & ~3u); else { bus_fault(a); return 0; }
    v >>= 8 * (a & 3); return size == 4 ? v : size == 2 ? v & 0xFFFF : v & 0xFF;
}
void soc_write(uint32_t a, uint32_t v, int size) {
    if (a - 0x28000000u < sizeof s_sram4) { memcpy(s_sram4 + (a - 0x28000000u), &v, (size_t)size); return; }
    if (a - RAM_BASE_ < RAM_SIZE_) { memcpy(chip_ram + (a - RAM_BASE_), &v, (size_t)size); return; }
    if (a - FLASH_BASE_ < FLASH_SIZE_) { if (s_flash_cr & 0x80000000u || !(s_flash_cr & 1)) { s_flash_sr |= 8; return; } memcpy(chip_flash + (a - FLASH_BASE_), &v, (size_t)size); cpu_code_changed(a, (uint32_t)size); s_flash_sr |= 1; return; }
    if (a - 0x40036400u < sizeof s_bkp) { memcpy(s_bkp + (a - 0x40036400u), &v, (size_t)size); return; }
    if (a >= 0x40000000u && a < 0x60000000u) {
        if (a >= 0x50000000u) a -= 0x10000000u;
        if (size < 4) { if ((a & ~3u) == 0x40013020u) { for (int i = 0; i < size; i++) spi_tx((uint8_t)(v >> 8 * i)); return; } if ((a & ~3u) != 0x40005428u && (a & ~3u) != 0x420C8080u) { uint32_t sh = 8 * (a & 3), m = (size == 2 ? 0xFFFFu : 0xFFu) << sh; v = (reg_read(a & ~3u) & ~m) | (v << sh & m); } a &= ~3u; }
        else if (a == 0x40013020u) { for (int i = 0; i < 4; i++) spi_tx((uint8_t)(v >> 8 * i)); return; }
        reg_write(a, v); return;
    }
    if (a >= 0xE000E000u && a < 0xE000F000u) { uint32_t o = a & 0xFFF; if (o >= 0x400 && o < 0x480) { memcpy(s_ipr + (o - 0x400), &v, (size_t)size); cpu_irq_check = true; return; } if (o >= 0xD18 && o < 0xD24) { memcpy(s_shpr + 4 + (o - 0xD18), &v, (size_t)size); cpu_irq_check = true; return; } if (size < 4) { uint32_t sh = 8 * (a & 3), m = (size == 2 ? 0xFFFFu : 0xFFu) << sh; v = (scs_read(a & ~3u) & ~m) | (v << sh & m); } scs_write(a & ~3u, v); return; }
    if (a >= 0xE0000000u && a < 0xE0100000u) { *plain(a & ~3u) = v; return; }
    bus_fault(a);
}

// ---------------------------------------------------------------- the board, as the page sees it
void chip_power_on(void) {                                                        // battery in
    memset(chip_ram, 0xA5, RAM_SIZE_); memset(s_sram4, 0, sizeof s_sram4); memset(s_bkp, 0, sizeof s_bkp); memset(s_npm, 0, sizeof s_npm); s_npm[0xE03] = 0; for (int i = 0; i < 8; i++) s_gpio[i].ext = 0;
    s_gpio[1].ext = 0x3400; s_gpio[2].ext = 0x1F15 | (s_card_in ? 0 : 0x20); s_gpio[3].ext = 4; s_faults = 0; uint64_t c = cpu.cycles; memset(&cpu, 0, sizeof cpu); cpu.cycles = c; s_rcc_csr = 0x0C000000u; memset(&K, 0, sizeof K); K.prer = 0x7F00FF; K.wut = 0xFFFF; K.base = -(int64_t)(c / 640000u); core_reset(0);
}
void chip_load(uint32_t offset, const uint8_t *d, uint32_t n) { if (offset < FLASH_SIZE_) { if (n > FLASH_SIZE_ - offset) n = FLASH_SIZE_ - offset; memcpy(chip_flash + offset, d, n); cpu_code_changed(FLASH_BASE_, FLASH_SIZE_); } }
void chip_erase(void) { memset(chip_flash, 0xFF, FLASH_SIZE_); s_optr &= ~(1u << 20); cpu_code_changed(FLASH_BASE_, FLASH_SIZE_); }
uint32_t chip_run(uint32_t us) {                                                  // returns the number of restarts the firmware asked for
    uint64_t end = cpu.cycles + US(us); uint32_t resets = 0;
    while (cpu.cycles < end) {
        if (cpu.wfi && s_scr & 4) { /* Stop 2: the core clock stops and comes back on HSI16 */ uint64_t t = s_ev[EV_SYSTICK]; s_ev[EV_SYSTICK] = ~0ull; cpu_until = cpu.cycles; cpu_run(end); if (!cpu.wfi) { *plain(0x46020C1C) = (*plain(0x46020C1C) & ~3u) | 1; *plain(0x46020C00) &= ~0x01001000u; clocks(); } (void)t; if (cpu.wfi) break; systick_arm(); cpu_until = cpu.cycles; continue; }
        uint64_t before = cpu.cycles; cpu_run(end);
        if (cpu.halted) { if (s_reset_req) { if (s_reset_req == 2 && (s_opt_next ^ s_optr) >> 20 & 1) { swap_banks(); chip_logf("Switched to the other firmware bank"); } if (s_reset_req == 2) s_optr = s_opt_next; s_reset_req = 0; cpu.halted = false; core_reset(0x10000000u); resets++; chip_logf("The firmware restarted itself"); if (resets > 8) break; continue; } if (cpu.cycles < end) cpu.cycles = end; break; }
        if (cpu.cycles == before) cpu.cycles = cpu_until < end ? cpu_until : end;
    }
    return resets;
}
void chip_button(int b, int down) { static const uint8_t port[5] = { 1, 1, 2, 2, 2 }, pin[5] = { 12, 13, 2, 0, 4 }; if (b >= 0 && b < 5) { pin_in(port[b], pin[b], !down); cpu_until = cpu.cycles; } }     // play, skip, back, volume down, volume up
void chip_headphones(int in) { if (s_hp_in == (bool)in) return; s_hp_in = in; if ((CR(0xD, 0) & 0xC0) == 0xC0) event(EV_HP, cpu.cycles + US(in ? 500000 : 100)); }
void chip_card(int in) { s_card_in = in; pin_in(2, 5, !in); cpu_until = cpu.cycles; }
void chip_battery(int mv) { s_vbat = mv; }
const float *chip_ink(void) { return s_ink; }
uint32_t chip_ink_event(void) { uint32_t e = s_ink_dirty; s_ink_dirty = 0; return e; }                                       // 1 scan, 2 flashing refresh
static float gain(uint8_t v) { return v == 0xFF ? 0 : powf(10, -0.025f * v); }                      // 0.5 dB steps
uint32_t chip_audio(float *out, uint32_t max) {                                   // stereo frames at chip_audio_rate(), with the DAC's volume applied
    uint32_t n = s_aw - s_ar; if (n > AUDIO_N) { s_ar = s_aw - AUDIO_N; n = AUDIO_N; } if (n > max) n = max;
    if (CR(7, 4) & 0x10) {                                                        // DSD as DoP: 16 one-bit samples in the middle of each word, averaged, then smoothed over 4 words
        static float h[2][4]; float g[2] = { gain(CR(7, 1)), gain(CR(7, 0)) };
        for (uint32_t i = 0; i < n; i++, s_ar++) for (int c = 0; c < 2; c++) { h[c][s_ar & 3] = (float)(2 * __builtin_popcount((uint32_t)s_audio[s_ar & (AUDIO_N - 1)][c] >> 8 & 0xFFFF) - 16) / 64; out[2 * i + c] = (h[c][0] + h[c][1] + h[c][2] + h[c][3]) * g[c]; }
        return n;
    }
    // with PCM_VOL_BEQA set, channel B follows channel A's volume register; the mute bits stay separate
    float g[2] = { CR(9, 3) & 2 ? 0 : gain(CR(9, 2)), CR(9, 3) & 1 ? 0 : gain(CR(9, CR(9, 3) & 0x40 ? 2 : 1)) };
    for (uint32_t i = 0; i < n; i++, s_ar++) for (int c = 0; c < 2; c++) out[2 * i + c] = (float)s_audio[s_ar & (AUDIO_N - 1)][c] * 0x1p-31f * g[c];
    return n;
}
uint32_t chip_audio_rate(void) { return s_audio_rate; }
uint32_t chip_stat(int k) { switch (k) { case 0: return s_hclk; case 1: return s_scans; case 2: return s_fulls; case 3: return S.nrd; case 4: return S.nwr; case 5: return cpu.halted; case 6: return cpu.wfi && s_scr & 4; case 7: return (uint32_t)(cpu_insns / 1000000u); case 8: return (uint32_t)s_audio_frames; case 9: return cpu.r[15]; case 10: return !(CR(2, 0) & 0x10); case 11: return CR(9, 2); } return 0; }
