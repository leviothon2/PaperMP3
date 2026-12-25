// Cortex-M33 (Armv8-M Mainline, DSP and single-precision FPU) for the sandbox. See README.md.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>

typedef struct {
    uint32_t r[16];                    // r15 = address of the instruction being run
    uint32_t n, z, c, v, q, ge, it;    // n, z, c, v, q are 0 or 1
    union { float s[32]; uint32_t w[32]; uint64_t d[16]; } fp;
    uint32_t fpscr, control, primask, basepri, faultmask, ipsr;
    uint32_t other_sp;                 // the stack pointer that is not in r13
    uint32_t splim[2];
    uint32_t excl, excl_on;
    bool wfi, event, halted;
    uint64_t cycles;                   // core clock cycles since power-on
    uint64_t stores;                   // changes whenever memory or a peripheral changes
} cpu_t;
extern cpu_t cpu;

#define FLASH_BASE_ 0x08000000u
#define FLASH_SIZE_ 0x00100000u
#define RAM_BASE_   0x20000000u
#define RAM_SIZE_   0x000C0000u
extern uint8_t chip_flash[FLASH_SIZE_], chip_ram[RAM_SIZE_];

// provided by soc.c
uint32_t soc_read(uint32_t a, int size);
void     soc_write(uint32_t a, uint32_t v, int size);
void     soc_sync(void);                                  // runs what is due and sets cpu_until
void     soc_fault(const char *what, uint32_t pc, uint32_t addr);
extern uint64_t cpu_until;                                // cpu_run returns to the peripherals at this cycle
extern bool cpu_irq_check;                       // something about interrupts changed

// provided by cpu.c
void cpu_reset(uint32_t vtor);
void cpu_run(uint64_t end);
void cpu_code_changed(uint32_t a, uint32_t len);
void cpu_exception(int num);                              // stacks and enters
int  nvic_next(void);                                     // soc.c: exception to take now, or 0
void nvic_taken(int num);
void nvic_returned(int num);
extern uint32_t cpu_vtor;
extern uint64_t cpu_insns;
extern int cpu_cpi;                                       // cycles counted per instruction
