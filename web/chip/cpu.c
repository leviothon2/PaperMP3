// Cortex-M33 interpreter. Each instruction is decoded once into a small record; code in flash keeps its records.
#include "cpu.h"
#include <stddef.h>

cpu_t cpu;
uint8_t chip_flash[FLASH_SIZE_], chip_ram[RAM_SIZE_];
uint32_t cpu_vtor; uint64_t cpu_insns, cpu_until; int cpu_cpi = 2; bool cpu_irq_check;

typedef struct { uint8_t op, d, n, m, a, st, sa, f; uint32_t imm; } dec_t;      // f: 1 sets flags, 2 sets flags outside IT, 128 is 4 bytes long
static dec_t s_code[FLASH_SIZE_ / 2];
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define R cpu.r
#define SX(v, b) ((int32_t)((uint32_t)(v) << (32 - (b))) >> (32 - (b)))
static inline uint32_t ror32(uint32_t v, uint32_t n) { n &= 31; return n ? v >> n | v << (32 - n) : v; }

enum { X_NEW, X_NOP, X_UND, X_ALU_I, X_ALU_R, X_ALU_RR, X_ADD_I, X_SUB_I, X_MOV_I, X_CMP_I, X_ADD_R, X_SUB_R, X_MOV_R, X_CMP_R, X_AND_R, X_ORR_R, X_LSL_I, X_LSR_I, X_ASR_I,
    X_SHIFT_R, X_ADR, X_ADDW, X_SUBW, X_MOVT, X_MOVW, X_B, X_BC, X_BL, X_BX, X_BLX, X_CBZ, X_CBNZ, X_TBB, X_TBH, X_IT, X_HINT, X_CPS, X_SVC, X_BKPT, X_MSR, X_MRS, X_CLREX, X_MOVPC, X_ADDPC,
    X_LDR_I, X_LDRB_I, X_LDRH_I, X_LDRSB_I, X_LDRSH_I, X_STR_I, X_STRB_I, X_STRH_I,
    X_LDR_R, X_LDRB_R, X_LDRH_R, X_LDRSB_R, X_LDRSH_R, X_STR_R, X_STRB_R, X_STRH_R,
    X_LDR_X, X_STR_X, X_LDRL, X_LDM, X_STM, X_PUSH, X_POP, X_LDRD, X_STRD, X_LDREX, X_STREX,
    X_SXTB, X_SXTH, X_UXTB, X_UXTH, X_EXT, X_REV, X_REV16, X_REVSH, X_RBIT, X_CLZ, X_SEL, X_QARITH, X_PARITH, X_PKH,
    X_SSAT, X_USAT, X_SSAT16, X_USAT16, X_SBFX, X_UBFX, X_BFI,
    X_MUL, X_MLA, X_MLS, X_SMULL, X_UMULL, X_SMLAL, X_UMLAL, X_UMAAL, X_SDIV, X_UDIV, X_SMLAXY, X_SMLAW, X_SMLAD, X_SMLSD, X_SMMLA, X_SMMLS, X_USADA8, X_SMLALXY, X_SMLALD, X_SMLSLD,
    X_TT, X_VLDR, X_VSTR, X_VLDRD, X_VSTRD, X_VLDM, X_VSTM, X_VMOV_SR, X_VMOV_RS, X_VMOV_DRR, X_VMOV_RRD, X_VMOV_SRR, X_VMOV_RRS, X_VMRS, X_VMSR, X_VMOV_DX, X_VMOV_XD,
    X_VADD, X_VSUB, X_VMUL, X_VNMUL, X_VDIV, X_VMLA, X_VMLS, X_VNMLA, X_VNMLS, X_VFMA, X_VFMS, X_VFNMA, X_VFNMS, X_VMOVI, X_VMOV, X_VABS, X_VNEG, X_VSQRT, X_VCMP, X_VCMPZ,
    X_VCVT_FS, X_VCVT_FU, X_VCVT_SF, X_VCVT_UF, X_VCVT_FIX, X_VCVT_HS, X_VCVT_SH, X_VRINT, X_VSEL, X_VMAXNM, X_VMINNM, X_VCVT_RM };

// ---------------------------------------------------------------- memory
static inline uint32_t rd32(uint32_t a) { uint32_t v; if (LIKELY(a - RAM_BASE_ <= RAM_SIZE_ - 4u)) memcpy(&v, chip_ram + (a - RAM_BASE_), 4); else if (a - FLASH_BASE_ <= FLASH_SIZE_ - 4) memcpy(&v, chip_flash + (a - FLASH_BASE_), 4); else v = soc_read(a, 4); return v; }
static inline uint32_t rd16(uint32_t a) { uint16_t v; if (LIKELY(a - RAM_BASE_ <= RAM_SIZE_ - 2)) memcpy(&v, chip_ram + (a - RAM_BASE_), 2); else if (a - FLASH_BASE_ <= FLASH_SIZE_ - 2) memcpy(&v, chip_flash + (a - FLASH_BASE_), 2); else v = (uint16_t)soc_read(a, 2); return v; }
static inline uint32_t rd8(uint32_t a)  { if (LIKELY(a - RAM_BASE_ < RAM_SIZE_)) return chip_ram[a - RAM_BASE_]; if (a - FLASH_BASE_ < FLASH_SIZE_) return chip_flash[a - FLASH_BASE_]; return soc_read(a, 1) & 0xFF; }
static inline void wr32(uint32_t a, uint32_t v) { if (LIKELY(a - RAM_BASE_ <= RAM_SIZE_ - 4u)) { uint32_t o; uint8_t *p = chip_ram + (a - RAM_BASE_); memcpy(&o, p, 4); cpu.stores += o != v; memcpy(p, &v, 4); } else { cpu.stores++; soc_write(a, v, 4); } }
static inline void wr16(uint32_t a, uint32_t v) { if (LIKELY(a - RAM_BASE_ <= RAM_SIZE_ - 2)) { uint16_t o, w = (uint16_t)v; uint8_t *p = chip_ram + (a - RAM_BASE_); memcpy(&o, p, 2); cpu.stores += o != w; memcpy(p, &w, 2); } else { cpu.stores++; soc_write(a, v & 0xFFFF, 2); } }
static inline void wr8(uint32_t a, uint32_t v)  { if (LIKELY(a - RAM_BASE_ < RAM_SIZE_)) { uint8_t *p = chip_ram + (a - RAM_BASE_); cpu.stores += *p != (uint8_t)v; *p = (uint8_t)v; } else { cpu.stores++; soc_write(a, v & 0xFF, 1); } }

// ---------------------------------------------------------------- decoder
static uint32_t thumb_imm(uint32_t i12, uint32_t *carry) {
    uint32_t b = i12 & 0xFF; *carry = 2;                                          // 2 = carry unchanged
    switch (i12 >> 8) { case 0: return b; case 1: return b << 16 | b; case 2: return b << 24 | b << 8; case 3: return b * 0x01010101u; }
    uint32_t v = ror32(0x80 | (b & 0x7F), i12 >> 7); *carry = v >> 31; return v;
}
static void shift_field(dec_t *o, uint32_t type, uint32_t n) { if (n == 0 && (type == 1 || type == 2)) n = 32; if (type == 3 && n == 0) { type = 4; n = 1; } o->st = (uint8_t)type; o->sa = (uint8_t)n; }

static void alu(dec_t *o, uint32_t op, bool s, uint32_t rn, uint32_t rd) {       // op = Thumb-2 numbering; the alu number goes in a
    // 0 and, 1 bic, 2 orr, 3 orn, 4 eor, 5 mov, 6 mvn, 8 add, 10 adc, 11 sbc, 13 sub, 14 rsb
    if (op == 2 && rn == 15) op = 5; else if (op == 3 && rn == 15) op = 6;
    o->a = (uint8_t)op; o->n = (uint8_t)rn; o->d = (uint8_t)rd; o->f = s ? 1 : 0;
    if (rd == 15 && s) o->d = 16;                                                // tst, teq, cmn, cmp: no result
}
static void simplify(dec_t *o) {
    if (o->op == X_ALU_I) { if (o->a == 8 && o->d < 15) o->op = X_ADD_I; else if (o->a == 13) o->op = o->d == 16 ? X_CMP_I : X_SUB_I; else if (o->a == 5 && o->st == 2) o->op = X_MOV_I; }
    else if (o->op == X_ALU_R && o->st == 0) {
        if (o->sa == 0) { if (o->a == 8 && o->d < 15) o->op = X_ADD_R; else if (o->a == 13) o->op = o->d == 16 ? X_CMP_R : X_SUB_R; else if (o->a == 5) o->op = X_MOV_R; else if (o->a == 0 && o->d < 15) o->op = X_AND_R; else if (o->a == 2) o->op = X_ORR_R; }
        else if (o->a == 5) o->op = X_LSL_I;
    } else if (o->op == X_ALU_R && o->a == 5 && o->st == 1 && o->sa < 32) o->op = X_LSR_I; else if (o->op == X_ALU_R && o->a == 5 && o->st == 2 && o->sa < 32) o->op = X_ASR_I;
}

static void decode16(uint32_t pc, uint32_t h, dec_t *o) {
    uint32_t d = h & 7, n = h >> 3 & 7, m = h >> 6 & 7; o->f = 0;
    switch (h >> 12) {
    case 0: case 1:
        if ((h >> 11) < 3) { o->op = X_ALU_R; alu(o, 5, true, 15, d); o->m = (uint8_t)n; shift_field(o, h >> 11, h >> 6 & 31); }
        else { o->op = h >> 10 & 1 ? X_ALU_I : X_ALU_R; alu(o, h >> 9 & 1 ? 13 : 8, true, n, d); if (h >> 10 & 1) { o->imm = m; o->st = 2; } else { o->m = (uint8_t)m; o->st = o->sa = 0; } }
        o->f = 2; simplify(o); return;
    case 2: case 3: { uint32_t k = h >> 11 & 3, r = h >> 8 & 7; o->op = X_ALU_I; o->imm = h & 0xFF; o->st = 2; alu(o, (uint32_t[]){ 5, 13, 8, 13 }[k], true, r, r); if (k == 1) o->d = 16; o->f = k == 1 ? 1 : 2; simplify(o); return; }
    case 4:
        if (!(h >> 10 & 3)) {
            uint32_t k = h >> 6 & 15; static const uint8_t t[16] = { 0, 4, 32, 33, 34, 10, 11, 35, 0, 14, 13, 8, 2, 40, 1, 6 };
            if (t[k] >= 32 && t[k] < 40) { o->op = X_SHIFT_R; o->d = o->n = (uint8_t)d; o->m = (uint8_t)n; o->st = t[k] - 32; o->f = 2; return; }
            if (t[k] == 40) { o->op = X_MUL; o->d = (uint8_t)d; o->n = (uint8_t)n; o->m = (uint8_t)d; o->f = 2; return; }
            if (k == 9) { o->op = X_ALU_I; alu(o, 14, true, n, d); o->imm = 0; o->st = 2; o->f = 2; return; }
            o->op = X_ALU_R; alu(o, t[k], true, d, d); o->m = (uint8_t)n; o->st = o->sa = 0; o->f = 2;
            if (k == 8 || k == 10 || k == 11) { o->d = 16; o->f = 1; }
            simplify(o); return;
        }
        if ((h >> 10 & 3) == 1) {
            uint32_t rd = d | (h >> 4 & 8), rm = h >> 3 & 15;
            switch (h >> 8 & 3) {
            case 0: if (rd == 15) { o->op = X_ADDPC; o->m = (uint8_t)rm; return; } o->op = X_ALU_R; alu(o, 8, false, rd, rd); o->m = (uint8_t)rm; o->st = o->sa = 0; if (rm != 15) simplify(o); return;
            case 1: o->op = X_CMP_R; o->a = 13; o->d = 16; o->n = (uint8_t)rd; o->m = (uint8_t)rm; o->f = 1; return;
            case 2: if (rd == 15) { o->op = X_MOVPC; o->m = (uint8_t)rm; return; } o->op = rm == 15 ? X_ADR : X_MOV_R; o->d = (uint8_t)rd; o->m = (uint8_t)rm; if (rm == 15) o->imm = pc + 4; return;
            default: o->op = h & 0x80 ? X_BLX : X_BX; o->m = (uint8_t)rm; return;
            }
        }
        o->op = X_LDRL; o->d = h >> 8 & 7; o->imm = ((pc + 4) & ~3u) + (h & 0xFF) * 4; return;
    case 5: { static const uint8_t t[8] = { X_STR_R, X_STRH_R, X_STRB_R, X_LDRSB_R, X_LDR_R, X_LDRH_R, X_LDRB_R, X_LDRSH_R }; o->op = t[h >> 9 & 7]; o->d = (uint8_t)d; o->n = (uint8_t)n; o->m = (uint8_t)m; o->sa = 0; return; }
    case 6: o->op = h & 0x800 ? X_LDR_I : X_STR_I; o->d = (uint8_t)d; o->n = (uint8_t)n; o->imm = (h >> 6 & 31) * 4; return;
    case 7: o->op = h & 0x800 ? X_LDRB_I : X_STRB_I; o->d = (uint8_t)d; o->n = (uint8_t)n; o->imm = h >> 6 & 31; return;
    case 8: o->op = h & 0x800 ? X_LDRH_I : X_STRH_I; o->d = (uint8_t)d; o->n = (uint8_t)n; o->imm = (h >> 6 & 31) * 2; return;
    case 9: o->op = h & 0x800 ? X_LDR_I : X_STR_I; o->d = h >> 8 & 7; o->n = 13; o->imm = (h & 0xFF) * 4; return;
    case 10: o->d = h >> 8 & 7; if (h & 0x800) { o->op = X_ADD_I; o->a = 8; o->n = 13; o->imm = (h & 0xFF) * 4; } else { o->op = X_ADR; o->imm = ((pc + 4) & ~3u) + (h & 0xFF) * 4; } return;
    case 11: switch (h >> 8 & 15) {
        case 0: o->op = h & 0x80 ? X_SUB_I : X_ADD_I; o->a = h & 0x80 ? 13 : 8; o->d = o->n = 13; o->imm = (h & 0x7F) * 4; return;
        case 1: case 3: case 9: case 11: o->op = h & 0x800 ? X_CBNZ : X_CBZ; o->n = (uint8_t)d; o->imm = pc + 4 + ((h >> 3 & 31) * 2 | (h >> 3 & 64)); return;
        case 2: o->op = (uint8_t)(uint8_t[]){ X_SXTH, X_SXTB, X_UXTH, X_UXTB }[h >> 6 & 3]; o->d = (uint8_t)d; o->m = (uint8_t)n; o->sa = 0; return;
        case 4: case 5: o->op = X_PUSH; o->imm = (h & 0xFF) | (h & 0x100) << 6; return;
        case 6: if ((h & 0xE8) == 0x60) { o->op = X_CPS; o->imm = h & 0x13; return; } break;
        case 10: if ((h >> 6 & 3) != 2) { o->op = (uint8_t[]){ X_REV, X_REV16, 0, X_REVSH }[h >> 6 & 3]; o->d = (uint8_t)d; o->m = (uint8_t)n; return; } break;
        case 12: case 13: o->op = X_POP; o->imm = (h & 0xFF) | (h & 0x100) << 7; return;
        case 14: o->op = X_BKPT; return;
        case 15: if (h & 15) { o->op = X_IT; o->imm = h & 0xFF; } else { o->op = X_HINT; o->imm = h >> 4 & 15; } return;
        } o->op = X_UND; return;
    case 12: { uint32_t r = h >> 8 & 7; o->n = (uint8_t)r; o->imm = h & 0xFF; o->op = h & 0x800 ? X_LDM : X_STM; o->a = 0; o->f = 0; o->sa = h & 0x800 ? !(h >> r & 1) : 1; return; }       // sa = writeback
    case 13: { uint32_t c = h >> 8 & 15; if (c == 15) { o->op = X_SVC; return; } if (c == 14) break; o->op = X_BC; o->a = (uint8_t)c; o->imm = pc + 4 + (uint32_t)(SX(h & 0xFF, 8) * 2); return; }
    case 14: o->op = X_B; o->imm = pc + 4 + (uint32_t)(SX(h & 0x7FF, 11) * 2); return;
    }
    o->op = X_UND;
}

static void decode_fp(uint32_t h, uint32_t k, dec_t *o) {
    bool dbl = (k >> 8 & 15) == 11; uint32_t D = h >> 6 & 1, N = k >> 7 & 1, M = k >> 5 & 1, vd = k >> 12, vn = h & 15, vm = k & 15, sd = vd << 1 | D, sn = vn << 1 | N, sm = vm << 1 | M;
    o->op = X_UND; o->d = (uint8_t)sd; o->n = (uint8_t)sn; o->m = (uint8_t)sm; o->f = 128;
    if ((h & 0xFF00) == 0xEC00) {                                                 // loads, stores and 64-bit moves
        if ((h & 0xFFE0) == 0xEC40) {
            if ((k & 0xD0) != 0x10) return; o->a = (uint8_t)vn; o->st = (uint8_t)vd; bool to = h & 0x10;
            if (dbl) { o->op = to ? X_VMOV_RRD : X_VMOV_DRR; o->m = (uint8_t)vm; } else o->op = to ? X_VMOV_RRS : X_VMOV_SRR; return;
        }
        o->op = h & 0x10 ? X_VLDM : X_VSTM; o->n = (uint8_t)vn; o->imm = k & 0xFF; if (dbl) { o->d = (uint8_t)(vd << 1); o->imm &= ~1u; } o->a = h >> 8 & 1; o->sa = h >> 5 & 1; return;    // a = decrement before
    }
    if ((h & 0xFF00) == 0xED00) {
        if (h & 0x20) { o->op = h & 0x10 ? X_VLDM : X_VSTM; o->n = (uint8_t)vn; o->imm = k & 0xFF; if (dbl) { o->d = (uint8_t)(vd << 1); o->imm &= ~1u; } o->a = 1; o->sa = 1; return; }
        o->op = h & 0x10 ? (dbl ? X_VLDRD : X_VLDR) : dbl ? X_VSTRD : X_VSTR; o->n = (uint8_t)vn; if (dbl) o->d = (uint8_t)vd; o->imm = (k & 0xFF) * 4; if (!(h & 0x80)) o->imm = -o->imm; return;
    }
    if ((h & 0xFF00) == 0xFE00) {
        if (dbl) return;
        if (!(h & 0x80)) { if (k & 0x40) return; o->op = X_VSEL; o->a = (uint8_t)(uint8_t[]){ 0, 6, 10, 12 }[h >> 4 & 3]; return; }
        if ((h & 0xB0) == 0x80) { o->op = k & 0x40 ? X_VMINNM : X_VMAXNM; return; }
        if ((h & 0xBC) == 0xB8 && (k & 0xD0) == 0x40) { o->op = X_VRINT; o->a = (uint8_t[]){ 4, 0, 1, 2 }[h & 3]; return; }           // a: 0 nearest even, 1 up, 2 down, 3 to zero, 4 nearest away
        if ((h & 0xBC) == 0xBC && (k & 0x50) == 0x40) { o->op = X_VCVT_RM; o->a = (uint8_t[]){ 4, 0, 1, 2 }[h & 3]; o->st = k >> 7 & 1; return; }
        return;
    }
    if (k & 0x10) {                                                               // 32-bit moves
        uint32_t t = k >> 12, op = h >> 5 & 7;
        if (!dbl) { if (op == 0) { o->op = h & 0x10 ? X_VMOV_RS : X_VMOV_SR; o->a = (uint8_t)t; } else if (op == 7 && vn == 1) { o->op = h & 0x10 ? X_VMRS : X_VMSR; o->a = (uint8_t)t; } return; }
        if ((op & 6) == 0 && !(k & 0x60)) { o->op = h & 0x10 ? X_VMOV_XD : X_VMOV_DX; o->a = (uint8_t)t; o->n = (uint8_t)(vn << 1 | op); }
        return;
    }
    if (dbl) return;
    bool o6 = k & 0x40;
    switch (h >> 4 & 11) {
    case 0: o->op = o6 ? X_VMLS : X_VMLA; return; case 1: o->op = o6 ? X_VNMLA : X_VNMLS; return; case 2: o->op = o6 ? X_VNMUL : X_VMUL; return; case 3: o->op = o6 ? X_VSUB : X_VADD; return;
    case 8: if (!o6) o->op = X_VDIV; return; case 9: o->op = o6 ? X_VFNMA : X_VFNMS; return; case 10: o->op = o6 ? X_VFMS : X_VFMA; return;
    }
    if (!o6) { uint32_t i = (h & 15) << 4 | (k & 15); o->op = X_VMOVI; o->imm = (i & 0x80) << 24 | (i & 0x40 ? 0x3E000000u : 0x40000000u) | (i & 0x3F) << 19; return; }
    bool t = k & 0x80;
    switch (h & 15) {
    case 0: o->op = t ? X_VABS : X_VMOV; return; case 1: o->op = t ? X_VSQRT : X_VNEG; return;
    case 2: o->op = X_VCVT_HS; o->a = t; return; case 3: o->op = X_VCVT_SH; o->a = t; return;
    case 4: o->op = X_VCMP; return; case 5: o->op = X_VCMPZ; return;
    case 6: o->op = X_VRINT; o->a = t ? 3 : 0; return; case 7: if (!t) { o->op = X_VRINT; o->a = 0; } return;
    case 8: o->op = t ? X_VCVT_SF : X_VCVT_UF; return;
    case 12: o->op = X_VCVT_FU; o->a = t; return; case 13: o->op = X_VCVT_FS; o->a = t; return;
    case 10: case 11: case 14: case 15: { uint32_t size = t ? 32 : 16; o->op = X_VCVT_FIX; o->a = (uint8_t)((h >> 2 & 1) | (h & 1) << 1); o->st = (uint8_t)size; o->sa = (uint8_t)(size - (vm << 1 | M)); return; }     // a bit0: to fixed, bit1: unsigned
    }
}

static void decode32(uint32_t pc, uint32_t h, uint32_t k, dec_t *o) {
    uint32_t rn = h & 15, rt = k >> 12, rd = k >> 8 & 15, rm = k & 15; o->f = 128; o->op = X_UND;
#define DONE(x) do { o->op = x; o->f |= 128; return; } while (0)
    if ((h & 0xEC00) == 0xEC00) { if (((k >> 8 & 15) | 1) == 11) { decode_fp(h, k, o); o->f |= 128; } return; }
    if ((h & 0xFE00) == 0xE800) {
        if (!(h & 0x40)) {                                                        // ldm, stm
            uint32_t k2 = h >> 7 & 3; if (k2 != 1 && k2 != 2) return; o->n = (uint8_t)rn; o->imm = k; o->sa = h >> 5 & 1; o->a = k2 == 2; o->op = h & 0x10 ? X_LDM : X_STM; return;
        }
        o->n = (uint8_t)rn; o->imm = (k & 0xFF) * 4;
        if (h & 0x120) {                                                          // ldrd, strd
            if (!(h & 0x80)) o->imm = -o->imm; o->d = (uint8_t)rt; o->m = (uint8_t)rd; o->a = h >> 8 & 1; o->sa = h >> 5 & 1; o->op = h & 0x10 ? X_LDRD : X_STRD; return;
        }
        if (!(h & 0x80)) {
            if (!(h & 0x10) && rt == 15) { if ((k & 0x3F) == 0) { o->op = X_TT; o->d = (uint8_t)rd; } return; }
            o->d = (uint8_t)rt; o->st = 4; if (h & 0x10) o->op = X_LDREX; else { o->op = X_STREX; o->m = (uint8_t)rd; } o->a = 1; return;
        }
        uint32_t op = k >> 4 & 15; bool l = h & 0x10; o->imm = 0;
        if (op < 2 && l) { o->m = (uint8_t)rm; o->op = op ? X_TBH : X_TBB; return; }
        o->st = (uint8_t)(1 << (op & 3)); if ((op & 3) == 3) return; o->d = (uint8_t)rt; o->m = (uint8_t)rm;
        if (op >> 2 == 1 || op >> 2 == 3) { o->a = 1; o->op = l ? X_LDREX : X_STREX; return; }                 // ldrexb.. and ldaex..
        if (op >> 2 == 2) { o->sa = 0; o->op = l ? (uint8_t[]){ X_LDRB_I, X_LDRH_I, X_LDR_I }[op & 3] : (uint8_t[]){ X_STRB_I, X_STRH_I, X_STR_I }[op & 3]; return; }     // lda, stl
        return;
    }
    if ((h & 0xFE00) == 0xEA00) {                                                 // data processing, shifted register
        uint32_t op = h >> 5 & 15; bool s = h & 0x10; uint32_t n = (k >> 10 & 0x1C) | (k >> 6 & 3), ty = k >> 4 & 3;
        if (op == 6) { o->op = X_PKH; o->d = (uint8_t)rd; o->n = (uint8_t)rn; o->m = (uint8_t)rm; o->a = k >> 5 & 1; o->sa = (uint8_t)n; return; }
        if (op == 5 || op == 7 || op == 9 || op == 12 || op == 15) return;
        o->op = X_ALU_R; alu(o, op, s, rn, rd); o->m = (uint8_t)rm; shift_field(o, ty, n); simplify(o); o->f |= 128; return;
    }
    if ((h & 0xF800) == 0xF000 && !(k & 0x8000)) {
        uint32_t i12 = (h & 0x400) << 1 | (k >> 4 & 0x700) | (k & 0xFF);
        if (!(h & 0x200)) { uint32_t op = h >> 5 & 15, c; if (op == 5 || op == 6 || op == 7 || op == 9 || op == 12 || op == 15) return; o->op = X_ALU_I; alu(o, op, h & 0x10, rn, rd); o->imm = thumb_imm(i12, &c); o->st = (uint8_t)c; simplify(o); o->f |= 128; return; }
        o->d = (uint8_t)rd; o->n = (uint8_t)rn; uint32_t lsb = (k >> 10 & 0x1C) | (k >> 6 & 3), w = k & 31;
        switch (h >> 4 & 31) {
        case 0: if (rn == 15) { o->op = X_ADR; o->imm = ((pc + 4) & ~3u) + i12; } else { o->op = X_ADDW; o->imm = i12; } return;
        case 10: if (rn == 15) { o->op = X_ADR; o->imm = ((pc + 4) & ~3u) - i12; } else { o->op = X_SUBW; o->imm = i12; } return;
        case 4: o->op = X_MOVW; o->imm = rn << 12 | i12; return; case 12: o->op = X_MOVT; o->imm = (rn << 12 | i12) << 16; return;
        case 16: case 18: if ((h & 0x20) && !lsb) { o->op = X_SSAT16; o->a = (uint8_t)(w & 15) + 1; return; } o->op = X_SSAT; o->a = (uint8_t)w + 1; o->m = (uint8_t)rn; shift_field(o, h & 0x20 ? 2 : 0, lsb); return;
        case 24: case 26: if ((h & 0x20) && !lsb) { o->op = X_USAT16; o->a = (uint8_t)w & 15; return; } o->op = X_USAT; o->a = (uint8_t)w; o->m = (uint8_t)rn; shift_field(o, h & 0x20 ? 2 : 0, lsb); return;
        case 20: o->op = X_SBFX; o->sa = (uint8_t)lsb; o->a = (uint8_t)w + 1; return; case 28: o->op = X_UBFX; o->sa = (uint8_t)lsb; o->a = (uint8_t)w + 1; return;
        case 22: if (w < lsb) return; o->op = X_BFI; o->sa = (uint8_t)lsb; o->imm = (0xFFFFFFFFu >> (31 - (w - lsb))) << lsb; return;
        } return;
    }
    if ((h & 0xF800) == 0xF000) {                                                 // branches and system
        uint32_t s = h >> 10 & 1, j1 = k >> 13 & 1, j2 = k >> 11 & 1;
        if (k & 0x1000) {
            int32_t off = SX(s << 24 | (1 ^ j1 ^ s) << 23 | (1 ^ j2 ^ s) << 22 | (h & 0x3FF) << 12 | (k & 0x7FF) << 1, 25); if (!(k & 0x4000)) { o->op = X_B; } else o->op = X_BL; o->imm = pc + 4 + (uint32_t)off; return;
        }
        if (k & 0x4000) return;
        if ((h >> 7 & 7) != 7) { o->op = X_BC; o->a = h >> 6 & 15; o->imm = pc + 4 + (uint32_t)SX(s << 20 | j2 << 19 | j1 << 18 | (h & 0x3F) << 12 | (k & 0x7FF) << 1, 21); return; }
        switch (h >> 4 & 0x7F) {
        case 0x38: case 0x39: o->op = X_MSR; o->n = (uint8_t)rn; o->imm = k & 0xFF; o->a = k >> 10 & 3; return;
        case 0x3A: if ((k >> 8 & 7) == 0) { o->op = X_HINT; o->imm = k & 0xFF; if (o->imm > 5) o->op = X_NOP; return; } return;
        case 0x3B: o->op = (k >> 4 & 15) == 2 ? X_CLREX : X_NOP; return;
        case 0x3E: case 0x3F: o->op = X_MRS; o->d = (uint8_t)rd; o->imm = k & 0xFF; return;
        } return;
    }
    if ((h & 0xFE00) == 0xF800) {                                                 // single loads and stores
        uint32_t size = h >> 5 & 3; bool l = h & 0x10, sg = h & 0x100; o->d = (uint8_t)rt; o->n = (uint8_t)rn; if (size == 3) return;
        static const uint8_t LI[6] = { X_LDRB_I, X_LDRH_I, X_LDR_I, X_LDRSB_I, X_LDRSH_I, X_UND }, LR[6] = { X_LDRB_R, X_LDRH_R, X_LDR_R, X_LDRSB_R, X_LDRSH_R, X_UND }, SI[3] = { X_STRB_I, X_STRH_I, X_STR_I }, SR[3] = { X_STRB_R, X_STRH_R, X_STR_R };
        uint32_t ix = size + (sg ? 3 : 0); if (!l && sg) return;
        if (l && rt == 15 && size != 2) { o->op = X_NOP; return; }                // preload hints
        if (l && rn == 15) { o->imm = ((pc + 4) & ~3u) + (h & 0x80 ? (k & 0xFFF) : -(k & 0xFFF)); if (size == 2) { o->op = X_LDRL; return; } o->op = X_LDR_X; o->st = (uint8_t)ix; o->a = 4; return; }
        if (h & 0x80) { o->imm = k & 0xFFF; o->op = l ? LI[ix] : SI[size]; return; }
        if (!(k & 0x800)) { if (k & 0x7C0) return; o->m = (uint8_t)rm; o->sa = k >> 4 & 3; o->op = l ? LR[ix] : SR[size]; return; }
        bool P = k & 0x400, U = k & 0x200, W = k & 0x100; o->imm = U ? k & 0xFF : -(k & 0xFF); if (!P && !W) return;
        if (P && !W) { o->op = l ? LI[ix] : SI[size]; return; }
        o->op = l ? X_LDR_X : X_STR_X; o->st = (uint8_t)ix; o->a = P ? 1 : 2; return;                          // a: 1 pre-index, 2 post-index, 4 literal
    }
    if ((h & 0xFF00) == 0xFA00) {
        if ((k & 0xF000) != 0xF000) return; o->d = (uint8_t)rd; o->n = (uint8_t)rn; o->m = (uint8_t)rm; uint32_t op = h >> 4 & 15, k4 = k >> 4 & 15;
        if (op < 8 && k4 == 0) { o->op = X_SHIFT_R; o->st = (uint8_t)(op >> 1); o->f |= op & 1; return; }
        if (op < 6 && (k4 & 8)) {                                                 // extend, with optional add
            o->sa = (k4 & 3) * 8; o->a = (uint8_t)op;
            if (rn == 15 && op != 2 && op != 3) { o->op = (uint8_t[]){ X_SXTH, X_UXTH, 0, 0, X_SXTB, X_UXTB }[op]; return; }
            o->op = X_EXT; return;
        }
        if (op >= 8 && !(k4 & 8)) { o->op = X_PARITH; o->a = op & 7; o->st = k4 & 7; if (o->st == 3 || o->st == 7 || o->a == 3 || o->a == 7) o->op = X_UND; return; }
        if ((k4 & 12) == 8) switch (op) {
            case 8: o->op = X_QARITH; o->a = k4 & 3; return;
            case 9: o->op = (uint8_t[]){ X_REV, X_REV16, X_RBIT, X_REVSH }[k4 & 3]; return;
            case 10: if (k4 == 8) o->op = X_SEL; return; case 11: if (k4 == 8) o->op = X_CLZ; return;
        }
        return;
    }
    if ((h & 0xFF80) == 0xFB00) {
        o->d = (uint8_t)rd; o->n = (uint8_t)rn; o->m = (uint8_t)rm; o->a = (uint8_t)rt; uint32_t k4 = k >> 4 & 3; o->st = (uint8_t)k4;
        switch (h >> 4 & 7) {
        case 0: o->op = k4 == 0 ? (rt == 15 ? X_MUL : X_MLA) : k4 == 1 ? X_MLS : X_UND; return;
        case 1: o->op = X_SMLAXY; return; case 2: o->op = X_SMLAD; return; case 3: o->op = X_SMLAW; return; case 4: o->op = X_SMLSD; return;
        case 5: o->op = X_SMMLA; return; case 6: o->op = X_SMMLS; return; case 7: o->op = X_USADA8; return;
        }
    }
    if ((h & 0xFF80) == 0xFB80) {
        o->d = (uint8_t)rd; o->n = (uint8_t)rn; o->m = (uint8_t)rm; o->a = (uint8_t)rt; uint32_t k4 = k >> 4 & 15; o->st = (uint8_t)k4;
        switch (h >> 4 & 7) {
        case 0: o->op = X_SMULL; return; case 1: o->op = X_SDIV; return; case 2: o->op = X_UMULL; return; case 3: o->op = X_UDIV; return;
        case 4: o->op = k4 == 0 ? X_SMLAL : (k4 & 12) == 8 ? X_SMLALXY : (k4 & 14) == 12 ? X_SMLALD : X_UND; return;
        case 5: o->op = (k4 & 14) == 12 ? X_SMLSLD : X_UND; return;
        case 6: o->op = k4 == 0 ? X_UMLAL : k4 == 6 ? X_UMAAL : X_UND; return;
        }
    }
}

void cpu_code_changed(uint32_t a, uint32_t len) {
    uint32_t o = (a - FLASH_BASE_) / 2, n = len / 2 + 2; if (o) o--; for (uint32_t i = 0; i < n && o + i < FLASH_SIZE_ / 2; i++) s_code[o + i].op = X_NEW;
}

static dec_t *decode(uint32_t pc, dec_t *o) {
    uint32_t h = rd16(pc); memset(o, 0, sizeof *o);
    if ((h & 0xE000) == 0xE000 && (h & 0x1800)) decode32(pc, h, rd16(pc + 2), o); else decode16(pc, h, o);
    if (o->op == X_NEW) o->op = X_UND; return o;
}

// ---------------------------------------------------------------- helpers
static inline bool cond(uint32_t c) {
    bool r; switch (c >> 1) { case 0: r = cpu.z; break; case 1: r = cpu.c; break; case 2: r = cpu.n; break; case 3: r = cpu.v; break; case 4: r = cpu.c && !cpu.z; break; case 5: r = cpu.n == cpu.v; break; case 6: r = !cpu.z && cpu.n == cpu.v; break; default: return true; }
    return r ^ (c & 1);
}
static inline uint32_t shift(uint32_t v, uint32_t t, uint32_t n, uint32_t *co) {       // n is 0 only for LSL, or 1..32 (RRX: t = 4)
    switch (t) {
    case 0: if (!n) return v; *co = n > 32 ? 0 : v >> (32 - n) & 1; return n > 31 ? 0 : v << n;
    case 1: if (!n) return v; *co = n > 32 ? 0 : v >> (n - 1) & 1; return n > 31 ? 0 : v >> n;
    case 2: if (!n) return v; if (n > 31) { *co = v >> 31; return (uint32_t)((int32_t)v >> 31); } *co = v >> (n - 1) & 1; return (uint32_t)((int32_t)v >> n);
    case 3: if (!n) return v; v = ror32(v, n); *co = v >> 31; return v;
    default: { uint32_t r = cpu.c << 31 | v >> 1; *co = v & 1; return r; }
    }
}
static inline uint32_t addc(uint32_t a, uint32_t b, uint32_t c, bool s) {
    uint64_t u = (uint64_t)a + b + c; uint32_t r = (uint32_t)u; if (s) { cpu.n = r >> 31; cpu.z = !r; cpu.c = u >> 32 & 1; cpu.v = (~(a ^ b) & (a ^ r)) >> 31; } return r;
}
static inline void nz(uint32_t r) { cpu.n = r >> 31; cpu.z = !r; }
static inline int32_t ssat(int64_t v, int b) { int64_t m = ((int64_t)1 << (b - 1)) - 1; if (v > m) { cpu.q = 1; return (int32_t)m; } if (v < -m - 1) { cpu.q = 1; return (int32_t)(-m - 1); } return (int32_t)v; }
static inline uint32_t usat(int64_t v, int b) { int64_t m = ((int64_t)1 << b) - 1; if (v > m) { cpu.q = 1; return (uint32_t)m; } if (v < 0) { cpu.q = 1; return 0; } return (uint32_t)v; }
static inline int32_t clip(int32_t v, int b) { int32_t m = (1 << (b - 1)) - 1; return v > m ? m : v < -m - 1 ? -m - 1 : v; }
static inline int32_t uclip(int32_t v, int b) { int32_t m = (1 << b) - 1; return v > m ? m : v < 0 ? 0 : v; }

static uint32_t parith(uint32_t op, uint32_t ty, uint32_t a, uint32_t b) {            // op: 0 add8, 1 add16, 2 asx, 4 sub8, 5 sub16, 6 sax; ty: 0 s, 1 q, 2 sh, 4 u, 5 uq, 6 uh
    uint32_t r = 0, ge = 0; bool u = ty & 4; ty &= 3;
    if (op == 0 || op == 4) { for (int i = 0; i < 4; i++) { int32_t x = u ? (a >> 8 * i & 0xFF) : SX(a >> 8 * i, 8), y = u ? (b >> 8 * i & 0xFF) : SX(b >> 8 * i, 8), v = op ? x - y : x + y; if (ty == 0) ge |= (u && !op ? v > 0xFF : v >= 0) << i; if (ty == 1) v = u ? uclip(v, 8) : clip(v, 8); if (ty == 2) v >>= 1; r |= (uint32_t)(v & 0xFF) << 8 * i; } }
    else {
        int32_t al = u ? (int32_t)(a & 0xFFFF) : SX(a, 16), ah = u ? (int32_t)(a >> 16) : (int32_t)a >> 16, bl = u ? (int32_t)(b & 0xFFFF) : SX(b, 16), bh = u ? (int32_t)(b >> 16) : (int32_t)b >> 16; bool sl, sh; int32_t lo, hi;
        if (op == 1) { lo = al + bl; hi = ah + bh; sl = sh = false; } else if (op == 5) { lo = al - bl; hi = ah - bh; sl = sh = true; } else if (op == 2) { lo = al - bh; hi = ah + bl; sl = true; sh = false; } else { lo = al + bh; hi = ah - bl; sl = false; sh = true; }
        if (ty == 0) { ge |= (u && !sl ? lo > 0xFFFF : lo >= 0) ? 3 : 0; ge |= (u && !sh ? hi > 0xFFFF : hi >= 0) ? 12 : 0; }
        if (ty == 1) { lo = u ? uclip(lo, 16) : clip(lo, 16); hi = u ? uclip(hi, 16) : clip(hi, 16); } if (ty == 2) { lo >>= 1; hi >>= 1; }
        r = (uint32_t)(lo & 0xFFFF) | (uint32_t)hi << 16;
    }
    if (ty == 0) cpu.ge = ge; return r;
}

static inline float fused(float a, float b, float c) {                                // a*b+c rounded once
    double p = (double)a * b, s = p + c; union { double d; uint64_t u; } x = { s };
    if (x.u & 1 || !isfinite(s)) return (float)s;
    double bb = s - p, e = (p - (s - bb)) + ((double)c - bb); if (e != 0) { if ((e > 0) == (s > 0)) x.u |= 1; else x.u -= 1; if (!(x.u & 1)) x.u |= 1; } return (float)x.d;
}
static float fround(float v, int mode) { switch (mode) { case 0: return rintf(v); case 1: return ceilf(v); case 2: return floorf(v); case 3: return truncf(v); default: return roundf(v); } }
static uint32_t f2s(double v) { return isnan(v) ? 0 : v >= 2147483648.0 ? 0x7FFFFFFF : v <= -2147483648.0 ? 0x80000000u : (uint32_t)(int32_t)v; }
static uint32_t f2u(double v) { return isnan(v) || v <= 0 ? 0 : v >= 4294967296.0 ? 0xFFFFFFFF : (uint32_t)v; }
static void fcmp(float a, float b) { uint32_t f = isnan(a) || isnan(b) ? 3 : a == b ? 6 : a < b ? 8 : 2; cpu.fpscr = (cpu.fpscr & 0x0FFFFFFF) | f << 28; }
static float h2f(uint32_t h) { uint32_t s = (h & 0x8000) << 16, e = h >> 10 & 31, m = h & 0x3FF; union { uint32_t u; float f; } x; if (e == 31) x.u = s | 0x7F800000 | m << 13; else if (e) x.u = s | (e + 112) << 23 | m << 13; else { x.f = (float)m * 0x1p-24f; x.u |= s; } return x.f; }
static uint32_t f2h(float f) { union { float f; uint32_t u; } x = { f }; uint32_t s = x.u >> 16 & 0x8000, a = x.u & 0x7FFFFFFF; if (a > 0x7F800000) return s | 0x7E00 | (a >> 13 & 0x3FF); if (a >= 0x477FF000) return s | 0x7C00; if (a < 0x38800000) { return s | (uint32_t)rintf(fabsf(f) * 0x1p24f); } uint32_t r = (a - 0x38000000) >> 13, rem = a & 0x1FFF; if (rem > 0x1000 || (rem == 0x1000 && (r & 1))) r++; return s | r; }
#define NANFIX(x) do { if (__builtin_expect(isnan(x), 0)) cpu.fp.w[o->d] = 0x7FC00000; } while (0)

// ---------------------------------------------------------------- exceptions
static uint32_t xpsr(void) { return cpu.n << 31 | cpu.z << 30 | cpu.c << 29 | cpu.v << 28 | cpu.q << 27 | (cpu.it & 3) << 25 | 1u << 24 | cpu.ge << 16 | (cpu.it >> 2) << 10 | cpu.ipsr; }
static void set_xpsr(uint32_t p) { cpu.n = p >> 31; cpu.z = p >> 30 & 1; cpu.c = p >> 29 & 1; cpu.v = p >> 28 & 1; cpu.q = p >> 27 & 1; cpu.ge = p >> 16 & 15; cpu.it = (p >> 25 & 3) | (p >> 10 & 63) << 2; }
void cpu_exception(int num) {
    bool fp = cpu.control & 4, psp = !cpu.ipsr && (cpu.control & 2); uint32_t sp = R[13], al = sp >> 2 & 1; sp &= ~7u; sp -= fp ? 0x68 : 0x20;
    uint32_t f[8] = { R[0], R[1], R[2], R[3], R[12], R[14], R[15], xpsr() | al << 9 }; for (int i = 0; i < 8; i++) wr32(sp + 4 * i, f[i]);
    if (fp) { for (int i = 0; i < 16; i++) wr32(sp + 0x20 + 4 * i, cpu.fp.w[i]); wr32(sp + 0x60, cpu.fpscr); cpu.fpscr = 0; }
    R[13] = sp; R[14] = 0xFFFFFFA0u | (fp ? 0 : 0x10) | (cpu.ipsr ? 0 : 8) | (psp ? 4 : 0);
    if (psp) { uint32_t t = R[13]; R[13] = cpu.other_sp; cpu.other_sp = t; }
    cpu.control &= ~6u; cpu.ipsr = (uint32_t)num; cpu.it = 0; cpu.excl_on = 0; cpu.wfi = false; cpu.event = true; nvic_taken(num);
    uint32_t v = rd32(cpu_vtor + 4 * (uint32_t)num); R[15] = v & ~1u; cpu.cycles += 12;
}
static void exc_return(uint32_t e) {
    int num = (int)cpu.ipsr; bool thread = e & 8, psp = thread && (e & 4), fp = !(e & 0x10); nvic_returned(num); cpu.faultmask = 0;
    if (psp) { uint32_t t = R[13]; R[13] = cpu.other_sp; cpu.other_sp = t; }
    uint32_t sp = R[13], p = rd32(sp + 28); R[0] = rd32(sp); R[1] = rd32(sp + 4); R[2] = rd32(sp + 8); R[3] = rd32(sp + 12); R[12] = rd32(sp + 16); R[14] = rd32(sp + 20); uint32_t pc = rd32(sp + 24) & ~1u;
    if (fp) { for (int i = 0; i < 16; i++) cpu.fp.w[i] = rd32(sp + 0x20 + 4 * i); cpu.fpscr = rd32(sp + 0x60); }
    R[13] = sp + (fp ? 0x68 : 0x20) + (p & 0x200 ? 4 : 0); set_xpsr(p); cpu.ipsr = p & 0x1FF; cpu.control = (cpu.control & 1) | (psp ? 2 : 0) | (fp ? 4 : 0); R[15] = pc; cpu.excl_on = 0; cpu.cycles += 12; cpu_irq_check = true; cpu.event = true;
}
void cpu_reset(uint32_t vtor) { memset(&cpu, 0, offsetof(cpu_t, cycles)); cpu_vtor = vtor; R[13] = rd32(vtor) & ~3u; R[14] = 0xFFFFFFFF; R[15] = rd32(vtor + 4) & ~1u; }

static uint32_t mrs(uint32_t s) {
    bool psp = cpu.control & 2;
    switch (s) { case 0: case 1: case 2: case 3: return (xpsr() & 0xF80F0000) | (s & 1 ? cpu.ipsr : 0); case 5: return cpu.ipsr; case 6: case 7: return s == 7 ? cpu.ipsr : 0;
    case 8: return psp ? cpu.other_sp : R[13]; case 9: return psp ? R[13] : cpu.other_sp; case 10: case 11: return cpu.splim[s - 10]; case 16: return cpu.primask; case 17: case 18: return cpu.basepri; case 19: return cpu.faultmask; case 20: return cpu.control; } return 0;
}
static void msr(uint32_t s, uint32_t mask, uint32_t v) {
    bool psp = cpu.control & 2; cpu_irq_check = true;
    switch (s) { case 0: case 1: case 2: case 3: if (mask & 2) { cpu.n = v >> 31; cpu.z = v >> 30 & 1; cpu.c = v >> 29 & 1; cpu.v = v >> 28 & 1; cpu.q = v >> 27 & 1; } if (mask & 1) cpu.ge = v >> 16 & 15; break;
    case 8: if (psp) cpu.other_sp = v & ~3u; else R[13] = v & ~3u; break; case 9: if (psp) R[13] = v & ~3u; else cpu.other_sp = v & ~3u; break; case 10: case 11: cpu.splim[s - 10] = v & ~7u; break;
    case 16: cpu.primask = v & 1; break; case 17: cpu.basepri = v & 0xF0; break; case 18: v &= 0xF0; if (v && (v < cpu.basepri || !cpu.basepri)) cpu.basepri = v; break; case 19: cpu.faultmask = v & 1; break;
    case 20: { uint32_t n = v & 7; if (cpu.ipsr) n = (n & ~2u) | (cpu.control & 2); if ((n ^ cpu.control) & 2) { uint32_t t = R[13]; R[13] = cpu.other_sp; cpu.other_sp = t; } cpu.control = n; break; } }
}

// A loop that polls without changing anything can't end before the next event, so time skips to it.
static uint32_t s_loop_pc, s_loop_r[15]; static uint64_t s_loop_st; static uint32_t s_loop_f;
static inline void loop_check(uint32_t from) {
    uint32_t f = cpu.n | cpu.z << 1 | cpu.c << 2 | cpu.v << 3;
    if (from == s_loop_pc && s_loop_st == cpu.stores && f == s_loop_f && !memcmp(s_loop_r, R, 60)) { if (cpu.cycles < cpu_until) cpu.cycles = cpu_until; }
    else { s_loop_pc = from; s_loop_st = cpu.stores; s_loop_f = f; memcpy(s_loop_r, R, 60); }
}

// ---------------------------------------------------------------- run
#define FAULT(why, ad) do { R[15] = pc; soc_fault(why, pc, ad); goto next_check; } while (0)
void cpu_run(uint64_t end) {
    dec_t tmp; uint32_t loops = 0;
    while (cpu.cycles < end && !cpu.halted) {
        if (cpu.cycles >= cpu_until) soc_sync();
        if (cpu_irq_check) { cpu_irq_check = false; int e = nvic_next(); if (e) cpu_exception(e); }
        if (cpu.wfi) { cpu.cycles = cpu_until < end ? cpu_until : end; continue; }
        uint64_t stop = cpu_until < end ? cpu_until : end; int64_t left = ((int64_t)(stop - cpu.cycles) + cpu_cpi - 1) / cpu_cpi; int64_t left0 = left;
        while (left-- > 0) {
            uint32_t pc = R[15]; const dec_t *o; uint32_t ofs = pc - FLASH_BASE_;
            if (LIKELY(ofs < FLASH_SIZE_ - 2)) { dec_t *e = &s_code[ofs >> 1]; if (__builtin_expect(e->op == X_NEW, 0)) decode(pc, e); o = e; }
            else if (pc - RAM_BASE_ < RAM_SIZE_ - 2) { o = decode(pc, &tmp); }
            else { soc_fault("Tried to run code outside flash and RAM", pc, pc); left0 -= left; goto next_check; }
            uint32_t npc = pc + (o->f & 128 ? 4 : 2); uint32_t it = cpu.it; bool s = (o->f & 1) || ((o->f & 2) && !it);
            if (__builtin_expect(it != 0, 0) && o->op != X_IT) { cpu.it = it & 7 ? (it & 0xE0) | (it << 1 & 0x1F) : 0; if (!cond(it >> 4)) { R[15] = npc; continue; } }
            #define D R[o->d]
            #define N R[o->n]
            #define M R[o->m]
            #define A R[o->a]
            #define FD cpu.fp.s[o->d]
            #define FN cpu.fp.s[o->n]
            #define FM cpu.fp.s[o->m]
            switch (o->op) {
            case X_NOP: break;
            case X_ADD_I: if (s) D = addc(N, o->imm, 0, true); else D = N + o->imm; break;
            case X_SUB_I: if (o->d == 15) { npc = (N - o->imm) & ~1u; break; } if (s) D = addc(N, ~o->imm, 1, true); else D = N - o->imm; break;
            case X_MOV_I: D = o->imm; if (s) nz(o->imm); break;
            case X_CMP_I: addc(N, ~o->imm, 1, true); break;
            case X_ADD_R: if (s) D = addc(N, M, 0, true); else D = N + M; break;
            case X_SUB_R: if (s) D = addc(N, ~M, 1, true); else D = N - M; break;
            case X_CMP_R: addc(N, ~M, 1, true); break;
            case X_MOV_R: { uint32_t v = M; D = v; if (s) nz(v); break; }
            case X_AND_R: { uint32_t v = N & M; D = v; if (s) nz(v); break; }
            case X_ORR_R: { uint32_t v = N | M; D = v; if (s) nz(v); break; }
            case X_LSL_I: { uint32_t v = M, r = v << o->sa; if (s) { cpu.c = v >> (32 - o->sa) & 1; nz(r); } D = r; break; }
            case X_LSR_I: { uint32_t v = M, r = v >> o->sa; if (s) { cpu.c = v >> (o->sa - 1) & 1; nz(r); } D = r; break; }
            case X_ASR_I: { uint32_t v = M, r = (uint32_t)((int32_t)v >> o->sa); if (s) { cpu.c = v >> (o->sa - 1) & 1; nz(r); } D = r; break; }
            case X_ALU_I: case X_ALU_R: {
                uint32_t b, c = cpu.c, a = o->n < 15 ? N : pc + 4, r; if (o->op == X_ALU_I) { b = o->imm; if (o->st != 2) c = o->st; } else b = shift(o->m == 15 ? pc + 4 : M, o->st, o->sa, &c);
                switch (o->a) { case 0: r = a & b; goto lg; case 1: r = a & ~b; goto lg; case 2: r = a | b; goto lg; case 3: r = a | ~b; goto lg; case 4: r = a ^ b; goto lg; case 5: r = b; goto lg; case 6: r = ~b; lg: if (s) { nz(r); cpu.c = c; } break;
                case 8: r = addc(a, b, 0, s); break; case 10: r = addc(a, b, cpu.c, s); break; case 11: r = addc(a, ~b, cpu.c, s); break; case 13: r = addc(a, ~b, 1, s); break; default: r = addc(b, ~a, 1, s); break; }
                if (o->d < 15) D = r; break; }
            case X_SHIFT_R: { uint32_t c = cpu.c, v = N, k = M & 0xFF; if (o->st == 3 && k) { uint32_t q = k & 31; v = q ? ror32(v, q) : v; c = v >> 31; } else v = shift(v, o->st, k, &c); D = v; if (s) { nz(v); cpu.c = c; } break; }
            case X_ADR: D = o->imm; break;
            case X_ADDW: D = N + o->imm; break; case X_SUBW: D = N - o->imm; break; case X_MOVW: D = o->imm; break; case X_MOVT: D = (D & 0xFFFF) | o->imm; break;
            case X_B: npc = o->imm; if (npc <= pc && ++loops) { R[15] = npc; loop_check(pc); if (cpu.cycles >= stop) { left0 = 0; left = 0; goto next_check; } } break;
            case X_BC: if (cond(o->a)) { npc = o->imm; if (npc < pc) { R[15] = npc; loop_check(pc); if (cpu.cycles >= stop) { left0 = 0; left = 0; goto next_check; } } } break;
            case X_BL: R[14] = (pc + 4) | 1; npc = o->imm; break;
            case X_BLX: { uint32_t t = M; R[14] = npc | 1; if (!(t & 1)) FAULT("Jumped to an address that is not Thumb code", t); npc = t & ~1u; break; }
            case X_MOVPC: npc = (o->m == 15 ? pc + 4 : M) & ~1u; break; case X_ADDPC: npc = (pc + 4 + M) & ~1u; break;
            case X_BX: { uint32_t t = M; if (t >= 0xFF000000u && cpu.ipsr) { exc_return(t); goto next_check1; } if (!(t & 1)) FAULT("Jumped to an address that is not Thumb code", t); npc = t & ~1u; break; }
            case X_CBZ: if (!N) npc = o->imm; break; case X_CBNZ: if (N) npc = o->imm; break;
            case X_TBB: npc = pc + 4 + 2 * rd8((o->n == 15 ? pc + 4 : N) + M); break; case X_TBH: npc = pc + 4 + 2 * rd16((o->n == 15 ? pc + 4 : N) + 2 * M); break;
            case X_IT: cpu.it = o->imm; break;
            case X_HINT: if (o->imm == 3 || o->imm == 2) { R[15] = npc; if (o->imm == 2 && cpu.event) { cpu.event = false; break; } cpu.wfi = true; cpu_irq_check = true; goto next_check1; } if (o->imm == 4) cpu.event = true; break;
            case X_CPS: if (o->imm & 2) cpu.primask = o->imm >> 4 & 1; if (o->imm & 1) cpu.faultmask = o->imm >> 4 & 1; R[15] = npc; cpu_irq_check = true; goto next_check1;
            case X_SVC: R[15] = npc; cpu_exception(11); goto next_check1;
            case X_MSR: R[15] = npc; msr(o->imm, o->a >> 0, N); goto next_check1; case X_MRS: D = mrs(o->imm); break;
            case X_CLREX: cpu.excl_on = 0; break;
            case X_LDR_I: { uint32_t v = rd32(N + o->imm); if (o->d == 15) { npc = v & ~1u; break; } D = v; break; }
            case X_LDRB_I: D = rd8(N + o->imm); break; case X_LDRH_I: D = rd16(N + o->imm); break; case X_LDRSB_I: D = (uint32_t)(int8_t)rd8(N + o->imm); break; case X_LDRSH_I: D = (uint32_t)(int16_t)rd16(N + o->imm); break;
            case X_STR_I: wr32(N + o->imm, D); break; case X_STRB_I: wr8(N + o->imm, D); break; case X_STRH_I: wr16(N + o->imm, D); break;
            case X_LDR_R: { uint32_t v = rd32(N + (M << o->sa)); if (o->d == 15) { npc = v & ~1u; break; } D = v; break; }
            case X_LDRB_R: D = rd8(N + (M << o->sa)); break; case X_LDRH_R: D = rd16(N + (M << o->sa)); break; case X_LDRSB_R: D = (uint32_t)(int8_t)rd8(N + (M << o->sa)); break; case X_LDRSH_R: D = (uint32_t)(int16_t)rd16(N + (M << o->sa)); break;
            case X_STR_R: wr32(N + (M << o->sa), D); break; case X_STRB_R: wr8(N + (M << o->sa), D); break; case X_STRH_R: wr16(N + (M << o->sa), D); break;
            case X_LDR_X: { uint32_t b = o->a == 4 ? 0 : N, a = o->a == 2 ? b : b + o->imm, v; switch (o->st) { case 0: v = rd8(a); break; case 1: v = rd16(a); break; case 2: v = rd32(a); break; case 3: v = (uint32_t)(int8_t)rd8(a); break; default: v = (uint32_t)(int16_t)rd16(a); } if (o->a != 4) N = b + o->imm; if (o->d == 15) { if (v >= 0xFF000000u && cpu.ipsr) { exc_return(v); goto next_check1; } npc = v & ~1u; } else D = v; break; }
            case X_STR_X: { uint32_t b = N, a = o->a == 2 ? b : b + o->imm, v = D; if (o->st == 0) wr8(a, v); else if (o->st == 1) wr16(a, v); else wr32(a, v); N = b + o->imm; break; }
            case X_LDRL: { uint32_t v = rd32(o->imm); if (o->d == 15) npc = v & ~1u; else D = v; break; }
            case X_PUSH: { uint32_t l = o->imm, a = R[13] - 4 * (uint32_t)__builtin_popcount(l); R[13] = a; while (l) { int i = __builtin_ctz(l); wr32(a, R[i]); a += 4; l &= l - 1; } break; }
            case X_POP: { uint32_t l = o->imm & 0x7FFF, a = R[13]; R[13] += 4 * (uint32_t)__builtin_popcount(o->imm); while (l) { int i = __builtin_ctz(l); R[i] = rd32(a); a += 4; l &= l - 1; } if (o->imm & 0x8000) { uint32_t v = rd32(a); if (v >= 0xFF000000u && cpu.ipsr) { exc_return(v); goto next_check1; } npc = v & ~1u; } break; }
            case X_LDM: { uint32_t l = o->imm, a = N, n = 4 * (uint32_t)__builtin_popcount(l); if (o->a) a -= n; uint32_t w = o->a ? a : a + n; if (o->sa && !(l >> o->n & 1)) N = w; uint32_t t = l & 0x7FFF; while (t) { int i = __builtin_ctz(t); R[i] = rd32(a); a += 4; t &= t - 1; } if (l & 0x8000) { uint32_t v = rd32(a); if (v >= 0xFF000000u && cpu.ipsr) { exc_return(v); goto next_check1; } npc = v & ~1u; } break; }
            case X_STM: { uint32_t l = o->imm, a = N, n = 4 * (uint32_t)__builtin_popcount(l); if (o->a) a -= n; uint32_t w = o->a ? a : a + n; while (l) { int i = __builtin_ctz(l); wr32(a, R[i]); a += 4; l &= l - 1; } if (o->sa) N = w; break; }
            case X_LDRD: { uint32_t b = o->n == 15 ? (pc + 4) & ~3u : N, a = o->a ? b + o->imm : b; uint32_t v = rd32(a), w = rd32(a + 4); if (o->sa) N = b + o->imm; D = v; M = w; break; }
            case X_STRD: { uint32_t b = N, a = o->a ? b + o->imm : b; wr32(a, D); wr32(a + 4, M); if (o->sa) N = b + o->imm; break; }
            case X_LDREX: { uint32_t a = N + o->imm; D = o->st == 1 ? rd8(a) : o->st == 2 ? rd16(a) : rd32(a); cpu.excl = a; cpu.excl_on = 1; break; }
            case X_STREX: { uint32_t a = N + o->imm; if (cpu.excl_on && cpu.excl == a) { if (o->st == 1) wr8(a, D); else if (o->st == 2) wr16(a, D); else wr32(a, D); M = 0; } else M = 1; cpu.excl_on = 0; break; }
            case X_SXTB: D = (uint32_t)(int8_t)ror32(M, o->sa); break; case X_SXTH: D = (uint32_t)(int16_t)ror32(M, o->sa); break; case X_UXTB: D = (uint8_t)ror32(M, o->sa); break; case X_UXTH: D = (uint16_t)ror32(M, o->sa); break;
            case X_EXT: { uint32_t v = ror32(M, o->sa), b = o->n == 15 ? 0 : N; switch (o->a) { case 0: D = b + (uint32_t)(int16_t)v; break; case 1: D = b + (uint16_t)v; break; case 4: D = b + (uint32_t)(int8_t)v; break; case 5: D = b + (uint8_t)v; break;
                case 2: { uint32_t lo = (uint32_t)(int8_t)v, hi = (uint32_t)(int8_t)(v >> 16); D = ((b + lo) & 0xFFFF) | ((b >> 16) + hi) << 16; break; } default: D = ((b + (v & 0xFF)) & 0xFFFF) | ((b >> 16) + (v >> 16 & 0xFF)) << 16; } break; }
            case X_REV: D = __builtin_bswap32(M); break; case X_REV16: { uint32_t v = __builtin_bswap32(M); D = v >> 16 | v << 16; break; } case X_REVSH: D = (uint32_t)(int16_t)__builtin_bswap16((uint16_t)M); break;
            case X_RBIT: { uint32_t v = M; v = (v >> 1 & 0x55555555) | (v & 0x55555555) << 1; v = (v >> 2 & 0x33333333) | (v & 0x33333333) << 2; v = (v >> 4 & 0x0F0F0F0F) | (v & 0x0F0F0F0F) << 4; D = __builtin_bswap32(v); break; }
            case X_CLZ: D = M ? (uint32_t)__builtin_clz(M) : 32; break;
            case X_SEL: { uint32_t k = 0; for (int i = 0; i < 4; i++) if (cpu.ge >> i & 1) k |= 0xFFu << 8 * i; D = (N & k) | (M & ~k); break; }
            case X_QARITH: { int64_t m = (int32_t)M, n = (int32_t)N; if (o->a & 1) n = ssat(2 * n, 32); D = (uint32_t)ssat(o->a & 2 ? m - n : m + n, 32); break; }
            case X_PARITH: D = parith(o->a, o->st, N, M); break;
            case X_PKH: { uint32_t n = N, m = M; D = o->a ? (n & 0xFFFF0000) | ((uint32_t)((int32_t)m >> (o->sa ? o->sa : 31)) & 0xFFFF) : (n & 0xFFFF) | ((m << o->sa) & 0xFFFF0000); break; }
            case X_SSAT: { uint32_t c = 0; D = (uint32_t)ssat((int32_t)shift(M, o->st, o->sa, &c), o->a); break; } case X_USAT: { uint32_t c = 0; D = usat((int32_t)shift(M, o->st, o->sa, &c), o->a); break; }
            case X_SSAT16: { uint32_t v = N; int32_t lo = ssat((int16_t)v, o->a), hi = ssat((int32_t)v >> 16, o->a); D = (uint32_t)(lo & 0xFFFF) | (uint32_t)hi << 16; break; } case X_USAT16: { uint32_t v = N, lo = usat((int16_t)v, o->a), hi = usat((int32_t)v >> 16, o->a); D = lo | hi << 16; break; }
            case X_SBFX: { uint32_t sh = 32u - o->sa - o->a; D = (uint32_t)((int32_t)(N << sh) >> (32 - o->a)); break; } case X_UBFX: { uint32_t sh = 32u - o->sa - o->a; D = N << sh >> (32 - o->a); break; }
            case X_BFI: D = (D & ~o->imm) | (o->n == 15 ? 0 : (N << o->sa) & o->imm); break;
            case X_MUL: { uint32_t r = N * M; D = r; if (s) nz(r); break; } case X_MLA: D = A + N * M; break; case X_MLS: D = A - N * M; break;
            case X_SMULL: { int64_t r = (int64_t)(int32_t)N * (int32_t)M; A = (uint32_t)r; D = (uint32_t)(r >> 32); break; } case X_UMULL: { uint64_t r = (uint64_t)N * M; A = (uint32_t)r; D = (uint32_t)(r >> 32); break; }
            case X_SMLAL: { int64_t r = (int64_t)((uint64_t)D << 32 | A) + (int64_t)(int32_t)N * (int32_t)M; A = (uint32_t)r; D = (uint32_t)(r >> 32); break; } case X_UMLAL: { uint64_t r = ((uint64_t)D << 32 | A) + (uint64_t)N * M; A = (uint32_t)r; D = (uint32_t)(r >> 32); break; }
            case X_UMAAL: { uint64_t r = (uint64_t)N * M + A + D; A = (uint32_t)r; D = (uint32_t)(r >> 32); break; }
            case X_SDIV: { int32_t b = (int32_t)M; D = b ? (b == -1 ? 0u - N : (uint32_t)((int32_t)N / b)) : 0; break; } case X_UDIV: { uint32_t b = M; D = b ? N / b : 0; break; }
            case X_SMLAXY: { int32_t p = (int32_t)(int16_t)(o->st & 2 ? N >> 16 : N) * (int16_t)(o->st & 1 ? M >> 16 : M); if (o->a == 15) D = (uint32_t)p; else { int64_t r = (int64_t)p + (int32_t)A; if (r != (int32_t)r) cpu.q = 1; D = (uint32_t)r; } break; }
            case X_SMLAW: { int64_t p = ((int64_t)(int32_t)N * (int16_t)(o->st & 1 ? M >> 16 : M)) >> 16; if (o->a == 15) D = (uint32_t)p; else { int64_t r = p + (int32_t)A; if (r != (int32_t)r) cpu.q = 1; D = (uint32_t)r; } break; }
            case X_SMLAD: case X_SMLSD: { uint32_t n = N, m = o->st & 1 ? ror32(M, 16) : M; int64_t p = (int32_t)(int16_t)n * (int16_t)m, q = (int32_t)(int16_t)(n >> 16) * (int16_t)(m >> 16), r = (o->op == X_SMLAD ? p + q : p - q) + (o->a == 15 ? 0 : (int64_t)(int32_t)A); if (r != (int32_t)r) cpu.q = 1; D = (uint32_t)r; break; }
            case X_SMMLA: { int64_t r = (int64_t)(int32_t)N * (int32_t)M; if (o->a != 15) r = (int64_t)((uint64_t)r + ((uint64_t)A << 32)); if (o->st & 1) r = (int64_t)((uint64_t)r + 0x80000000u); D = (uint32_t)((uint64_t)r >> 32); break; }
            case X_SMMLS: { uint64_t r = ((uint64_t)A << 32) - (uint64_t)((int64_t)(int32_t)N * (int32_t)M); if (o->st & 1) r += 0x80000000u; D = (uint32_t)(r >> 32); break; }
            case X_USADA8: { uint32_t r = o->a == 15 ? 0 : A, n = N, m = M; for (int i = 0; i < 4; i++) { int32_t x = (int32_t)(n >> 8 * i & 0xFF) - (int32_t)(m >> 8 * i & 0xFF); r += (uint32_t)(x < 0 ? -x : x); } D = r; break; }
            case X_SMLALXY: { int64_t r = (int64_t)((uint64_t)D << 32 | A) + (int32_t)(int16_t)(o->st & 2 ? N >> 16 : N) * (int16_t)(o->st & 1 ? M >> 16 : M); A = (uint32_t)r; D = (uint32_t)(r >> 32); break; }
            case X_SMLALD: case X_SMLSLD: { uint32_t n = N, m = o->st & 1 ? ror32(M, 16) : M; int64_t p = (int32_t)(int16_t)n * (int16_t)m, q = (int32_t)(int16_t)(n >> 16) * (int16_t)(m >> 16), r = (int64_t)((uint64_t)D << 32 | A) + (o->op == X_SMLALD ? p + q : p - q); A = (uint32_t)r; D = (uint32_t)(r >> 32); break; }
            case X_TT: D = 0; break;
#define FPA() (cpu.control |= 4)
            case X_VLDR: FPA(); cpu.fp.w[o->d] = rd32((o->n == 15 ? (pc + 4) & ~3u : N) + o->imm); break; case X_VSTR: FPA(); wr32(N + o->imm, cpu.fp.w[o->d]); break;
            case X_VLDRD: { FPA(); uint32_t a = (o->n == 15 ? (pc + 4) & ~3u : N) + o->imm; cpu.fp.w[2 * o->d] = rd32(a); cpu.fp.w[2 * o->d + 1] = rd32(a + 4); break; } case X_VSTRD: { FPA(); uint32_t a = N + o->imm; wr32(a, cpu.fp.w[2 * o->d]); wr32(a + 4, cpu.fp.w[2 * o->d + 1]); break; }
            case X_VLDM: { FPA(); uint32_t a = N, n = o->imm; if (o->a) a -= 4 * n; if (o->sa) N = o->a ? a : a + 4 * n; for (uint32_t i = 0; i < n; i++) cpu.fp.w[(o->d + i) & 31] = rd32(a + 4 * i); break; }
            case X_VSTM: { FPA(); uint32_t a = N, n = o->imm; if (o->a) a -= 4 * n; if (o->sa) N = o->a ? a : a + 4 * n; for (uint32_t i = 0; i < n; i++) wr32(a + 4 * i, cpu.fp.w[(o->d + i) & 31]); break; }
            case X_VMOV_SR: FPA(); cpu.fp.w[o->n] = A; break; case X_VMOV_RS: FPA(); A = cpu.fp.w[o->n]; break;
            case X_VMOV_DX: FPA(); cpu.fp.w[o->n] = A; break; case X_VMOV_XD: FPA(); A = cpu.fp.w[o->n]; break;
            case X_VMOV_DRR: FPA(); cpu.fp.w[2 * o->m] = R[o->st]; cpu.fp.w[2 * o->m + 1] = A; break; case X_VMOV_RRD: FPA(); R[o->st] = cpu.fp.w[2 * o->m]; A = cpu.fp.w[2 * o->m + 1]; break;
            case X_VMOV_SRR: FPA(); cpu.fp.w[o->m] = R[o->st]; cpu.fp.w[(o->m + 1) & 31] = A; break; case X_VMOV_RRS: FPA(); R[o->st] = cpu.fp.w[o->m]; A = cpu.fp.w[(o->m + 1) & 31]; break;
            case X_VMRS: FPA(); if (o->a == 15) { uint32_t f = cpu.fpscr; cpu.n = f >> 31; cpu.z = f >> 30 & 1; cpu.c = f >> 29 & 1; cpu.v = f >> 28 & 1; } else A = cpu.fpscr; break; case X_VMSR: FPA(); cpu.fpscr = A; break;
            case X_VADD: FPA(); FD = FN + FM; NANFIX(FD); break; case X_VSUB: FPA(); FD = FN - FM; NANFIX(FD); break; case X_VMUL: FPA(); FD = FN * FM; NANFIX(FD); break; case X_VNMUL: FPA(); FD = -(FN * FM); NANFIX(FD); break; case X_VDIV: FPA(); FD = FN / FM; NANFIX(FD); break;
            case X_VMLA: { FPA(); float p = FN * FM; FD = FD + p; NANFIX(FD); break; } case X_VMLS: { FPA(); float p = FN * FM; FD = FD - p; NANFIX(FD); break; } case X_VNMLA: { FPA(); float p = FN * FM; FD = -FD - p; NANFIX(FD); break; } case X_VNMLS: { FPA(); float p = FN * FM; FD = p - FD; NANFIX(FD); break; }
            case X_VFMA: FPA(); FD = fused(FN, FM, FD); NANFIX(FD); break; case X_VFMS: FPA(); FD = fused(-FN, FM, FD); NANFIX(FD); break; case X_VFNMA: FPA(); FD = fused(-FN, FM, -FD); NANFIX(FD); break; case X_VFNMS: FPA(); FD = fused(FN, FM, -FD); NANFIX(FD); break;
            case X_VMOVI: FPA(); cpu.fp.w[o->d] = o->imm; break; case X_VMOV: FPA(); cpu.fp.w[o->d] = cpu.fp.w[o->m]; break; case X_VABS: FPA(); cpu.fp.w[o->d] = cpu.fp.w[o->m] & 0x7FFFFFFF; break; case X_VNEG: FPA(); cpu.fp.w[o->d] = cpu.fp.w[o->m] ^ 0x80000000u; break;
            case X_VSQRT: FPA(); FD = sqrtf(FM); NANFIX(FD); break; case X_VCMP: FPA(); fcmp(FD, FM); break; case X_VCMPZ: FPA(); fcmp(FD, 0); break;
            case X_VCVT_FS: { FPA(); float v = FM; cpu.fp.w[o->d] = f2s(o->a ? (double)truncf(v) : (double)rintf(v)); break; } case X_VCVT_FU: { FPA(); float v = FM; cpu.fp.w[o->d] = f2u(o->a ? (double)truncf(v) : (double)rintf(v)); break; }
            case X_VCVT_SF: FPA(); FD = (float)(int32_t)cpu.fp.w[o->m]; break; case X_VCVT_UF: FPA(); FD = (float)cpu.fp.w[o->m]; break;
            case X_VCVT_FIX: { FPA(); double k = (double)((uint64_t)1 << o->sa); uint32_t w = cpu.fp.w[o->d];
                if (o->a & 1) { double v = trunc((double)FD * k); uint32_t r; if (o->st == 32) r = o->a & 2 ? f2u(v) : f2s(v); else if (o->a & 2) r = isnan(v) || v <= 0 ? 0 : v >= 65535 ? 65535 : (uint32_t)v; else r = isnan(v) ? 0 : (uint32_t)(int32_t)(v >= 32767 ? 32767 : v <= -32768 ? -32768 : v); cpu.fp.w[o->d] = r; }
                else { double v = o->st == 32 ? (o->a & 2 ? (double)w : (double)(int32_t)w) : o->a & 2 ? (double)(uint16_t)w : (double)(int16_t)w; FD = (float)(v / k); } break; }
            case X_VCVT_HS: FPA(); FD = h2f(o->a ? cpu.fp.w[o->m] >> 16 : cpu.fp.w[o->m] & 0xFFFF); break; case X_VCVT_SH: { FPA(); uint32_t h = f2h(FM); cpu.fp.w[o->d] = o->a ? (cpu.fp.w[o->d] & 0xFFFF) | h << 16 : (cpu.fp.w[o->d] & 0xFFFF0000) | h; break; }
            case X_VRINT: FPA(); FD = fround(FM, o->a); NANFIX(FD); break; case X_VCVT_RM: { FPA(); double v = fround(FM, o->a); cpu.fp.w[o->d] = o->st ? f2s(v) : f2u(v); break; }
            case X_VSEL: FPA(); cpu.fp.w[o->d] = cond(o->a) ? cpu.fp.w[o->n] : cpu.fp.w[o->m]; break;
            case X_VMAXNM: { FPA(); float a = FN, b = FM; FD = isnan(a) ? b : isnan(b) ? a : a > b || (a == b && !signbit(a)) ? a : b; NANFIX(FD); break; } case X_VMINNM: { FPA(); float a = FN, b = FM; FD = isnan(a) ? b : isnan(b) ? a : a < b || (a == b && signbit(a)) ? a : b; NANFIX(FD); break; }
            default: FAULT(o->op == X_BKPT ? "Stopped at a breakpoint" : "Unknown instruction", rd16(pc) << 16 | rd16(pc + 2));
            }
            R[15] = npc;
            if (__builtin_expect(cpu_irq_check, 0)) goto next_check;
        }
        cpu.cycles += (uint64_t)(left0 * cpu_cpi); cpu_insns += (uint64_t)left0; continue;
    next_check1:
    next_check: { uint64_t n = left0 > left ? (uint64_t)(left0 - left) : 0; cpu.cycles += n * (uint64_t)cpu_cpi; cpu_insns += n; }
    }
}
