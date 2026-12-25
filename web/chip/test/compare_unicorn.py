"""Random instructions, run here and in Unicorn (QEMU's Arm core). Usage: compare_unicorn.py [count] [seed]. Needs: pip install unicorn"""
import ctypes, os, random, struct, subprocess, sys, collections
from unicorn import *; from unicorn.arm_const import *
here = os.path.dirname(os.path.abspath(__file__)); so = '/tmp/chipcpu.so'
subprocess.check_call(['gcc', '-O1', '-w', '-shared', '-fPIC', f'{here}/../cpu.c', f'{here}/cpu_stub.c', '-lm', '-o', so]); L = ctypes.CDLL(so)
count = int(sys.argv[1]) if len(sys.argv) > 1 else 200000; rnd = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS); uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M33)
RAM = 0x20000000; uc.mem_map(0x08000000, 0x100000); uc.mem_map(RAM, 0x10000)
uc.reg_write(UC_ARM_REG_CONTROL, 0) if False else None
uc.mem_map(0xE0000000, 0x100000)
REG = [UC_ARM_REG_R0 + i for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR]; SR = [UC_ARM_REG_S0 + i for i in range(32)]
edge = [0, 1, 2, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x00010000, 0xFFFF8000, 0x80008000, 0x7FFF7FFF, 31, 32, 33]
fedge = [0, 0x80000000, 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000, 0x3F000000, 0x40200000, 0x4F000000, 0xCF000000, 0x4B800001, 0x33800000, 0x3F7FFFFF]
def ins():
    k = rnd.random()
    if k < .3:
        h = rnd.randrange(0x10000)
        if h >> 11 in (0x1D, 0x1E, 0x1F) or h >> 12 == 13 and h >> 8 & 15 >= 14 or h >> 8 == 0xBE or (h >> 8 == 0xB6) or (h >> 8 == 0xBF) or (h >> 7) in (0x8E, 0x8F): return None
        return struct.pack('<H', h)
    if k < .55:   # FPU
        h = 0xEE00 | rnd.randrange(256) if rnd.random() < .8 else rnd.choice([0xEC00, 0xED00, 0xFE00]) | rnd.randrange(256); s = rnd.randrange(65536) & 0xF0FF | (0xA00 if rnd.random() < .93 else 0xB00)
        return struct.pack('<HH', h, s)
    c = rnd.randrange(6)
    if c == 0: h = 0xF000 | rnd.randrange(0x800); s = rnd.randrange(0x8000)
    elif c == 1: h = 0xEA00 | rnd.randrange(0x200); s = rnd.randrange(0x8000)
    elif c == 2: h = 0xF800 | rnd.randrange(0x200); s = rnd.randrange(65536)
    elif c == 3: h = 0xFA00 | rnd.randrange(0x100); s = 0xF000 | rnd.randrange(4096)
    elif c == 4: h = 0xFB00 | rnd.randrange(0x100); s = rnd.randrange(65536)
    else: h = 0xE800 | rnd.randrange(0x200); s = rnd.randrange(65536)
    return struct.pack('<HH', h, s)
def unpredictable(h, s):
    rn, rt, rd, rm = h & 15, s >> 12, s >> 8 & 15, s & 15; sp = (13, 15)
    if h >> 8 in (0xFA, 0xFB): return rm in sp or rd in sp or (rn in sp and not (h >> 8 == 0xFA and rn == 15 and h >> 4 & 15 in (0, 1, 4, 5) and s & 0x80)) or (h >> 7 == 0x1F7 and (rt in sp or rt == rd)) or (h >> 7 == 0x1F6 and (rt == 13 or rt == 15 and h >> 4 & 7 == 6)) or (h >> 7 == 0x1F5 and s >> 6 & 3 == 2 and h >> 4 & 15 in (9, 11) and rn != rm) or (h >> 7 == 0x1F7 and h >> 4 & 7 in (1, 3) and rt != 15)
    if h >> 9 == 0x74: return True if h & 0x40 == 0 and (s & 0xA000 or bin(s).count('1') < 2 or rn == 15 or h & 0x20 and s >> rn & 1) else h & 0x40 and (rn == 15 or rt in sp or rd in sp or rm in sp or rn in (rt, rd) or rt == rd)
    if h >> 9 == 0x75: return rm in sp or (rn in sp) or rd == 13 or (rd == 15 and not h & 0x10) or (rd == 15 and h >> 5 & 15 not in (0, 4, 8, 13))
    if h >> 11 == 0x1E and not s & 0x8000: return rd == 13 or rn == 13 or (rn == 15 and not h & 0x200 and h >> 5 & 15 not in (2, 3)) or (rd == 15 and (h & 0x200 or not h & 0x10 or h >> 5 & 15 not in (0, 4, 8, 13))) or (h & 0x200 and h >> 4 & 31 in (0, 10) and rn == 15) or (h & 0x200 and h >> 4 & 31 in (16, 18, 20, 24, 26, 28) and (rn == 15 or s & 0x20)) or (h & 0x200 and h >> 4 & 31 in (20, 28) and (s & 31) + ((s >> 10 & 0x1C) | (s >> 6 & 3)) > 31) or (h & 0x200 and h & 0x400)
    if h >> 9 == 0x7C: return rt in sp or rn == 15 or (not h & 0x80 and not s & 0x800 and rm in sp) or (h & 0x100 and not h & 0x10) or (not h & 0x80 and s & 0x900 == 0x900 and rn == rt)
    if h >> 8 == 0xEE and s & 0x10: return rt in sp
    if h & 0xFFB8 == 0xEEB8 and h & 2 and s & 0x40: return not s & 0x80 and (s & 15) * 2 + (s >> 5 & 1) > 16
    if h & 0xFFE0 == 0xEC40: return rt in sp or rn in sp or rt == rn or (s >> 8 & 15 == 10 and (s & 0x2F) == 0x2F)
    if h >> 9 == 0x76: n = s & 255; return rn == 15 or (not (h & 0x100 and not h & 0x20) and (n == 0 or (s >> 12) * 2 + (h >> 6 & 1) + n > 32 or s & 0x100 and (n > 32 or h & 0x40 or n & 1)))
    return False
bad = collections.Counter(); ex = {}; ran = 0; skip = 0; und = collections.Counter(); undex = {}
for t in range(count):
    b = ins()
    if not b: continue
    h = struct.unpack('<H', b[:2])[0]; s = struct.unpack('<H', b[2:4])[0] if len(b) == 4 else 0
    if len(b) == 4 and unpredictable(h, s): continue
    regs = [RAM + 0x4000 + 4 * rnd.randrange(64) if rnd.random() < .5 else rnd.choice(edge) if rnd.random() < .5 else rnd.getrandbits(32) for _ in range(13)] + [RAM + 0x8000 + 8 * rnd.randrange(16), rnd.getrandbits(32) | 1]
    fl = [rnd.getrandbits(5) << 27 | rnd.getrandbits(4) << 16, 0]; fp = [rnd.choice(fedge) if rnd.random() < .5 else struct.unpack('<I', struct.pack('<f', rnd.uniform(-1, 1) * 10 ** rnd.uniform(-6, 9)))[0] for _ in range(32)]
    ram = rnd.randbytes(256) * 256; code = b + b'\x00\xbf' * 4
    try:
        uc.mem_write(0x08001000, code); uc.ctl_remove_cache(0x08001000, 0x08001010); uc.mem_write(RAM, ram); uc.mem_write(0xE000ED88, struct.pack('<I', 0xF00000))
        uc.reg_write(UC_ARM_REG_XPSR, (fl[0] & 0xF8000000) | 1 << 24); fl[0] = fl[0] & 0xF8000000 | uc.reg_read(UC_ARM_REG_XPSR) & 0xF0000      # GE comes from the last run
        for r, v in zip(REG, regs): uc.reg_write(r, v)
        uc.reg_write(UC_ARM_REG_FPSCR, 0)
        for r, v in zip(SR, fp): uc.reg_write(r, v)
        uc.emu_start(0x08001001, 0x08001000 + 64, count=1); ok = True
    except UcError: ok = False
    R = (ctypes.c_uint32 * 16)(*regs, 0); F = (ctypes.c_uint32 * 2)(*fl); P = (ctypes.c_uint32 * 32)(*fp); M = (ctypes.c_uint8 * 65536).from_buffer_copy(ram)
    f = L.t_step(code, len(code), R, F, P, M, 65536, 1); key = f'{h:04x}' if len(b) == 2 else f'{h >> 4:03x}x {s >> 4 & 15:x}'
    if not ok or f:
        skip += 1
        if ok and f == 1: und[key] += 1; undex[key] = b.hex()
        continue
    ran += 1; ur = [uc.reg_read(r) for r in REG] + [uc.reg_read(UC_ARM_REG_PC) & ~1]; uf = uc.reg_read(UC_ARM_REG_XPSR) & 0xF80F0000; us = [uc.reg_read(r) for r in SR]; uv = uc.reg_read(UC_ARM_REG_FPSCR) & 0xF0000000
    d = []
    if list(R) != ur: d.append('r ' + ' '.join(f'{i}:{a:x}/{c:x}' for i, (a, c) in enumerate(zip(R, ur)) if a != c))
    if F[0] != uf: d.append(f'flags {F[0]:08x}/{uf:08x}')
    if F[1] != uv: d.append('fpscr')
    nan = lambda x: x & 0x7FFFFFFF > 0x7F800000
    if any(a != c and not (nan(a) and nan(c)) for a, c in zip(P, us)): d.append('s ' + ' '.join(f'{i}:{a:08x}/{c:08x}' for i, (a, c) in enumerate(zip(P, us)) if a != c))
    if bytes(M) != bytes(uc.mem_read(RAM, 65536)): d.append('mem')
    if d: bad[key] += 1; ex.setdefault(key, (b.hex(), d, [hex(x) for x in regs]))
print('ran', ran, 'skipped', skip, 'different', sum(bad.values()), 'unknown here only', sum(und.values()))
for k, n in bad.most_common(25): print(n, k, ex[k][0], ex[k][1], ex[k][2])
for k, n in und.most_common(25): print('unknown', n, k, undex[k])
sys.exit(bool(bad))
