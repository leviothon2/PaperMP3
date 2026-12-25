// Runs single instructions for compare_unicorn.py
#include "../cpu.h"
int t_fault; uint32_t soc_read(uint32_t a, int s) { (void)a; (void)s; t_fault = 2; return 0; } void soc_write(uint32_t a, uint32_t v, int s) { (void)a; (void)v; (void)s; t_fault = 2; }
void soc_sync(void) { cpu_until = ~0ull; } void soc_fault(const char *w, uint32_t p, uint32_t a) { (void)w; (void)p; (void)a; t_fault = 1; cpu.halted = true; }
int nvic_next(void) { return 0; } void nvic_taken(int n) { (void)n; } void nvic_returned(int n) { (void)n; }
int t_step(const uint8_t *code, int len, uint32_t *r, uint32_t *fl, uint32_t *fp, uint8_t *ram, int ramlen, int n) {
    memset(&cpu, 0, sizeof cpu); memcpy(chip_flash + 0x1000, code, (size_t)len); cpu_code_changed(FLASH_BASE_ + 0x1000, 64); memcpy(chip_ram, ram, (size_t)ramlen);
    memcpy(cpu.r, r, 60); cpu.r[15] = FLASH_BASE_ + 0x1000; uint32_t f = fl[0]; cpu.n = f >> 31; cpu.z = f >> 30 & 1; cpu.c = f >> 29 & 1; cpu.v = f >> 28 & 1; cpu.q = f >> 27 & 1; cpu.ge = f >> 16 & 15;
    memcpy(cpu.fp.w, fp, 128); cpu.fpscr = fl[1]; t_fault = 0; cpu_cpi = 1; cpu_until = ~0ull; cpu_irq_check = false; cpu_run((uint64_t)n - 0);
    memcpy(r, cpu.r, 64); fl[0] = cpu.n << 31 | cpu.z << 30 | cpu.c << 29 | cpu.v << 28 | cpu.q << 27 | cpu.ge << 16; fl[1] = cpu.fpscr & 0xF0000000; memcpy(fp, cpu.fp.w, 128); memcpy(ram, chip_ram, (size_t)ramlen); return t_fault;
}
