#!/usr/bin/env python3
"""Differential test of the PPU instruction semantics against a reference PowerPC emulator (Unicorn 2.x / QEMU, 970 model).

For every integer, branch, load/store, CR and SPR instruction of the table (and with --family fp/vec/all floating point and AltiVec),
random encodings are translated by the emitter used for the game (`ppu-difftest-gen`), compiled into a runner, and executed on
thousands of random states (edge values: 0, 1, -1, INT_MIN/MAX, 0xffffffff, 64-bit boundaries, shift counts 0/31/32/63/64 ...). The same
programs run in Unicorn; final r0-r31, CR, XER (SO/OV/CA/byte count), LR, CTR and the 1 KiB memory window must be identical
(FP/VMX: FPRs, VRs, FPSCR.RN, VSCR.SAT). Results the ISA leaves undefined are not compared (divide by zero/overflow, the upper word of
divw/mulhw results and CR0 computed from it).

Unicorn 2.1.4 must be built with one fix, otherwise ctl_set_cpu_model(UC_CPU_PPC64_*) selects a 32-bit CPU (the index into ppc_cpus[]
lacks the offset of the 64-bit models): the CPU then runs in 32-bit mode, rejects the 64-bit instructions and has no usable FP/VMX.
    tar xf unicorn-2.1.4.tar.gz && python3 tools/ppu_difftest.py --patch-unicorn unicorn-2.1.4
    cmake -S unicorn-2.1.4/src -B ucb -DUNICORN_ARCH=ppc -DCMAKE_BUILD_TYPE=Release && cmake --build ucb -j4
    python3 -m venv uc-ppc && uc-ppc/bin/pip install unicorn==2.1.4 && cp ucb/libunicorn.so.2 uc-ppc/lib*/python3*/site-packages/unicorn/lib/
usage: uc-ppc/bin/python tools/ppu_difftest.py --build <cmake build dir> [--per-op 24] [--states 8] [--seed 1] [--family int|fp|vec|all]
"""
import argparse
import math
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
from collections import defaultdict

from unicorn import *
from unicorn.ppc_const import *

CODE, WIN, WINSZ = 0x1000, 0x10000, 0x400
VBUF, VOUT = 0x18000, 0x19000
K_ALU, K_MEMD, K_MEMX, K_BC, K_BCLR, K_BCCTR, K_RESERVE, K_STRING, K_FP, K_VEC, K_FPMEMD, K_FPMEMX, K_VMEM = range(13)
MASK64 = (1 << 64) - 1
UCP = sys.modules['unicorn.ppc_const']
GPR = [getattr(UCP, f'UC_PPC_REG_{i}') for i in range(32)]
FPR = [getattr(UCP, f'UC_PPC_REG_FPR{i}') for i in range(32)]
EDGE = [0, 1, 2, 3, MASK64, MASK64 - 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x100000000, 0x7FFFFFFFFFFFFFFF, 0x8000000000000000,
        0xFFFFFFFF80000000, 0xFFFFFFFF7FFFFFFF, 31, 32, 33, 63, 64, 65, 127, 128, 0xFFFF, 0x8000, 0xFFFFFFFFFFFF8000, 0x1234567890ABCDEF]
FP_SPECIAL = [0.0, -0.0, 1.0, -1.0, 0.5, 2.0, 3.0, 1.5, -2.5, 2.5, 3.5, 1e10, -1e10, 1e-10, 4294967296.0, 2147483647.0, -2147483648.0, 2147483648.0,
              -2147483649.0, 65536.5, 9.2233720368547748e18, -9.2233720368547758e18, 1.8446744073709552e19, float('inf'), float('-inf'), 5e-324, 1e-310,
              3.4028234663852886e38, 1e39, 0.1, 0.3, 1.0000001, 123456.789, -0.7, 7.5, -7.5, 8388608.5, 16777216.0, 1.1754943508222875e-38, 1e-40]
SINGLE_OPS = ('stfs', 'stfsu', 'stfsx', 'stfsux', 'fadds', 'fsubs', 'fmuls', 'fdivs', 'fsqrts', 'fmadds', 'fmsubs', 'fnmadds', 'fnmsubs', 'frsqrtes')
APPROX_VEC = ('vexptefp', 'vlogefp')
NEGATING_FMA = ('fnmadd', 'fnmsub', 'fnmadds', 'fnmsubs')
SOFTFLOAT_ESTIMATES = ('fres', 'frsqrte', 'frsqrtes')


def r64(rng):
    c = rng.random()
    if c < 0.40:
        return rng.choice(EDGE)
    if c < 0.55:
        return (rng.getrandbits(32) ^ (MASK64 if rng.random() < .5 else 0)) & MASK64 if rng.random() < .5 else rng.getrandbits(32)
    if c < 0.70:
        return rng.randrange(0, 130) if rng.random() < .5 else (-rng.randrange(1, 130)) & MASK64
    if c < 0.8:
        v = rng.getrandbits(32)
        return (v | (MASK64 << 32)) & MASK64 if v & 0x80000000 else v
    return rng.getrandbits(64)


def dbits(x):
    return struct.unpack('<Q', struct.pack('<d', x))[0]


def rfp(rng, single):
    c = rng.random()
    if c < 0.45:
        x = rng.choice(FP_SPECIAL)
    elif c < 0.7:
        x = struct.unpack('<f', struct.pack('<I', rng.getrandbits(32)))[0]
        if x != x:
            x = 1.0
    elif c < 0.85:
        x = (rng.random() - 0.5) * 10 ** rng.randrange(-6, 12)
    else:
        x = struct.unpack('<d', struct.pack('<Q', rng.getrandbits(64)))[0]
        if x != x or abs(x) > 1e300 or (0 < abs(x) < 1e-300):
            x = 2.0
    if single:
        try:
            x = struct.unpack('<f', struct.pack('<f', x))[0]
        except OverflowError:
            x = float('inf') if x > 0 else float('-inf')
    return dbits(x)


def rvec(rng):
    c = rng.random()
    if c < 0.4:  # float lanes
        out = b''
        for _ in range(4):
            x = rng.choice(FP_SPECIAL) if rng.random() < .5 else struct.unpack('<f', struct.pack('<I', rng.getrandbits(32)))[0]
            try:
                out += struct.pack('>f', x)
            except OverflowError:
                out += struct.pack('>f', float('inf') if x > 0 else float('-inf'))
        return out
    if c < 0.65:  # edge integer patterns
        pat = rng.choice([b'\x00', b'\xff', b'\x80', b'\x7f', b'\x01', b'\xfe', b'\x00\xff', b'\x80\x00', b'\x7f\xff', b'\x00\x00\x00\x01', b'\xff\xff\xff\xfe'])
        return (pat * 16)[:16]
    return bytes(rng.getrandbits(8) for _ in range(16))


def new_state(rng, single=False):
    st = {'gpr': [r64(rng) for _ in range(32)], 'cr': rng.getrandbits(32),
          'xer': (rng.getrandbits(3) << 29) | rng.getrandbits(7), 'lr': r64(rng), 'ctr': r64(rng),
          'mem': bytes(rng.getrandbits(8) for _ in range(WINSZ)), 'fpr': [rfp(rng, single) for _ in range(32)],
          'vr': [rvec(rng) for _ in range(32)], 'fpscr': rng.randrange(0, 4), 'vscr': rng.getrandbits(1)}
    return st


def fields(w):
    return (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31


def setup(kind, words, st, rng, end):
    w = words[0]
    d, a, b = fields(w)
    g = st['gpr']
    off = rng.randrange(0, 8)
    if kind in (K_MEMD, K_FPMEMD):
        al = 0 if ((w >> 26) in (46, 47)) else off  # lmw/stmw aligned
        g[a] = WIN + 0x200 + al
    elif kind in (K_MEMX, K_FPMEMX, K_VMEM):
        o = rng.randrange(-0x80, 0x80)
        if (w >> 26) == 31 and ((w >> 1) & 0x3FF) in (533, 661):  # lswx / stswx
            st['xer'] = (st['xer'] & ~0x7F) | rng.randrange(0, 25)
        if a == 0:
            g[b] = WIN + 0x200 + o + off
        else:
            g[a] = WIN + 0x200
            g[b] = (o + off) & MASK64
    elif kind == K_STRING:
        g[a] = WIN + 0x200 + off
    elif kind == K_BC:
        st['ctr'] = rng.choice([0, 1, 2, 3, 0x100000000, 0x100000001, r64(rng)])
    elif kind == K_BCLR:
        st['lr'] = end
        st['ctr'] = rng.choice([0, 1, 2, 3, 0x100000000, 0x100000001, r64(rng)])
    elif kind == K_BCCTR:
        st['ctr'] = end
    elif kind == K_RESERVE:
        g[4] = WIN + 0x200 + 8 * rng.randrange(0, 4)
        g[8] = WIN + 0x240 + 8 * rng.randrange(0, 4)
        if rng.random() < .3:
            g[8] = g[4]
        if rng.random() < .3:
            m = bytearray(st['mem'])
            m[g[4] - WIN:g[4] - WIN + 8] = struct.pack('>Q', g[7] if rng.random() < .5 else 0)
            st['mem'] = bytes(m)


def undefined_policy(text, w, st):
    """-> (skip_rd, low32_only, skip_cr0). Results that the ISA leaves undefined are not compared."""
    m = re.match(r'(divw|divwu|divd|divdu|mulhw|mulhwu)(o?)(\.?)\s', text + ' ')
    if not m:
        return False, False, False
    name, _, rc = m.groups()
    d, a, b = fields(w)
    ra, rb = st['gpr'][a], st['gpr'][b]
    undefined = False
    if name == 'divw':
        x = ra & 0xFFFFFFFF
        y = rb & 0xFFFFFFFF
        undefined = y == 0 or (x == 0x80000000 and y == 0xFFFFFFFF)
    elif name == 'divwu':
        undefined = (rb & 0xFFFFFFFF) == 0
    elif name == 'divd':
        undefined = rb == 0 or (ra == 1 << 63 and rb == MASK64)
    elif name == 'divdu':
        undefined = rb == 0
    low32 = name in ('divw', 'divwu', 'mulhw', 'mulhwu')
    skip_cr0 = bool(rc) and (low32 or undefined)
    return undefined, low32, skip_cr0


def lvx_w(v, a, b): return (31 << 26) | (v << 21) | (a << 16) | (b << 11) | (103 << 1)
def stvx_w(v, a, b): return (31 << 26) | (v << 21) | (a << 16) | (b << 11) | (231 << 1)
def addi_w(d, a, imm): return (14 << 26) | (d << 21) | (a << 16) | (imm & 0xFFFF)


def patch_unicorn(root):
    p = os.path.join(root, 'src/qemu/target/ppc/translate_init.inc.c')
    t = open(p).read()
    old = '''        free(cpu);
        return NULL;
    }
#else'''
    new = '''        free(cpu);
        return NULL;
    } else {
        uc->cpu_model += UC_CPU_PPC32_7457A_V1_2 + 1; /* index of a 64-bit model into ppc_cpus[] */
    }
#else'''
    if 'index of a 64-bit model' in t:
        print('already patched')
        return
    assert old in t, 'unexpected Unicorn source'
    open(p, 'w').write(t.replace(old, new, 1))
    print('patched', p)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == '--patch-unicorn':
        patch_unicorn(sys.argv[2])
        return 0
    ap = argparse.ArgumentParser()
    ap.add_argument('--build', required=True)
    ap.add_argument('--per-op', type=int, default=24)
    ap.add_argument('--states', type=int, default=8)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--family', default='int')
    ap.add_argument('--work', default=None)
    ap.add_argument('--show', type=int, default=3)
    ap.add_argument('--rn', type=int, default=-1, help='force FPSCR[RN] (default: random)')
    args = ap.parse_args()
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    work = args.work or tempfile.mkdtemp(prefix='ppudt-')
    os.makedirs(work, exist_ok=True)
    gen = os.path.join(args.build, 'tests', 'ppu-difftest-gen')
    subprocess.run([gen, work, str(args.per_op), str(args.seed), args.family], check=True, stdout=subprocess.DEVNULL)
    cxx = os.environ.get('CXX', 'c++')
    runner = os.path.join(work, 'runner')
    subprocess.run([cxx, '-std=c++17', '-O1', '-w', '-I' + os.path.join(repo, 'include'), '-I' + os.path.join(repo, 'tests'), os.path.join(work, 'gen.cpp'), '-o', runner], check=True)
    progs = []
    for line in open(os.path.join(work, 'programs.txt')):
        i, kind, text, words = line.rstrip('\n').split('|')
        progs.append((int(kind), text, [int(x, 16) for x in words.split(',')]))
    rng = random.Random(args.seed * 7919 + 1)

    mu = Uc(UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN)
    mu.ctl_set_cpu_model(UC_CPU_PPC64_970_V2_2)
    mu.mem_map(CODE, 0x1000)
    mu.mem_map(WIN, 0x10000)
    mu.reg_write(UC_PPC_REG_MSR, (1 << 63) | (1 << 13) | (1 << 25))
    # Unicorn's XER register access bypasses QEMU's split SO/OV/CA, so XER moves through mtxer/mfxer instructions
    mu.mem_write(CODE + 0x800, struct.pack('>II', (31 << 26) | (31 << 21) | (1 << 16) | (467 << 1), (31 << 26) | (0 << 21) | (1 << 16) | (339 << 1)))
    # vector registers have no API: they move through lvx/stvx (+ mtvscr/mfvscr) stages
    pro = [lvx_w(0, 0, 31), (4 << 26) | (0 << 11) | 1604]                       # lvx v0 <- vscr image ; mtvscr v0
    pro += [addi_w(31, 31, 16)]
    for i in range(32):
        pro += [lvx_w(i, 0, 31), addi_w(31, 31, 16)]
    epi = []
    for i in range(32):
        epi += [stvx_w(i, 0, 31), addi_w(31, 31, 16)]
    epi += [(4 << 26) | (0 << 21) | 1540, stvx_w(0, 0, 31)]                    # mfvscr v0 ; stvx v0
    mu.mem_write(CODE + 0x900, b''.join(struct.pack('>I', x) for x in pro))
    mu.mem_write(CODE + 0xB00, b''.join(struct.pack('>I', x) for x in epi))
    pro_end, epi_end = CODE + 0x900 + 4 * len(pro), CODE + 0xB00 + 4 * len(epi)
    assert mu.reg_read(UC_PPC_REG_MSR) & (1 << 63), 'Unicorn without the MSR fix: see the docstring'

    case_path = os.path.join(work, 'cases.bin')
    ncases = 0
    rejected = defaultdict(int)
    per_op_cases = defaultdict(int)
    names = {}
    out = open(case_path, 'wb')
    out.write(b'PDT2' + struct.pack('<I', 0))
    case_prog = []

    def pack_state(s, fp):
        b = struct.pack('<32Q', *s['gpr']) + struct.pack('<32Q', *s['fpr']) + b''.join(s['vr']) + struct.pack('<IIQQII', s['cr'], s['xer'], s['lr'], s['ctr'], s['fpscr'], s['vscr']) + s['mem']
        return b

    for pi, (kind, text, words) in enumerate(progs):
        end = CODE + 4 * len(words)
        mu.mem_write(CODE, b''.join(struct.pack('>I', w) for w in words))
        mu.ctl_remove_cache(CODE, CODE + 0x100)  # translated blocks of the previous program
        mnem = text.split()[0]
        key = re.sub(r'[o.]*$', '', mnem) if mnem not in ('mfocrf', 'addo') else mnem
        key = text.split(' ;')[0].split()[0].rstrip('.')
        vec_used = kind in (K_VEC, K_VMEM)
        fp_used = kind in (K_FP, K_FPMEMD, K_FPMEMX)
        for si in range(args.states):
            st = new_state(rng, key in SINGLE_OPS)
            setup(kind, words, st, rng, end)
            if args.rn >= 0:
                st['fpscr'] = args.rn
            if vec_used:
                st['fpscr'] = 0  # AltiVec always rounds to nearest; the generated code follows the host rounding mode
            if key in NEGATING_FMA:
                st['fpscr'] = 0  # QEMU negates before rounding, the ISA after: they only agree in round-to-nearest
            try:
                mu.reg_write(GPR[31], st['xer'])
                mu.emu_start(CODE + 0x800, CODE + 0x804, timeout=500000)
                if vec_used:
                    mu.mem_write(VBUF, bytes(12) + struct.pack('>I', st['vscr']) + b''.join(st['vr']))
                    mu.reg_write(GPR[31], VBUF)
                    mu.emu_start(CODE + 0x900, pro_end, timeout=500000)
                if fp_used:
                    for i in range(32):
                        mu.reg_write(FPR[i], st['fpr'][i])
                    mu.reg_write(UC_PPC_REG_FPSCR, st['fpscr'])
                mu.reg_write_batch(list(zip(GPR + [UC_PPC_REG_CR, UC_PPC_REG_LR, UC_PPC_REG_CTR],
                                            st['gpr'] + [st['cr'], st['lr'], st['ctr']])))
                mu.mem_write(WIN, st['mem'])
                mu.emu_start(CODE, end, timeout=500000)
                if mu.reg_read(UC_PPC_REG_PC) != end:
                    raise UcError(UC_ERR_EXCEPTION)
            except UcError:
                rejected[key] += 1
                continue
            vals = mu.reg_read_batch(GPR + [UC_PPC_REG_CR, UC_PPC_REG_LR, UC_PPC_REG_CTR])
            mem_after = bytes(mu.mem_read(WIN, WINSZ))
            mu.emu_start(CODE + 0x804, CODE + 0x808, timeout=500000)
            xer_after = mu.reg_read(GPR[0])
            ex = {'gpr': vals[:32], 'cr': vals[32] & 0xFFFFFFFF, 'xer': 0, 'lr': vals[33], 'ctr': vals[34],
                  'mem': mem_after, 'fpr': [0] * 32, 'vr': [bytes(16)] * 32, 'fpscr': 0, 'vscr': 0}
            if fp_used:
                ex['fpr'] = [mu.reg_read(FPR[i]) for i in range(32)]
                ex['fpscr'] = mu.reg_read(UC_PPC_REG_FPSCR) & 0xFFFFFFFF
            if vec_used:
                mu.reg_write(GPR[31], VOUT)
                mu.emu_start(CODE + 0xB00, epi_end, timeout=500000)
                raw = bytes(mu.mem_read(VOUT, 33 * 16))
                ex['vr'] = [raw[16 * i:16 * i + 16] for i in range(32)]
                ex['vscr'] = struct.unpack('>I', raw[32 * 16 + 12:32 * 16 + 16])[0]
            mu.emu_start(CODE + 0x804, CODE + 0x808, timeout=500000)
            ex['xer'] = mu.reg_read(GPR[0]) & 0xFFFFFFFF
            mask = 0xFFFFFFFF
            low32 = 0xFF
            flags = 0
            fpr_mask = vr_mask = 0
            if kind == K_ALU or kind == K_MEMX:
                undef, l32, skip_cr0 = undefined_policy(text, words[0], st)
                d = (words[0] >> 21) & 31
                if undef:
                    mask &= ~(1 << d)
                if l32 and not undef:
                    low32 = d
                if skip_cr0:
                    flags |= 1
            if fp_used:
                flags |= 2
                fpr_mask = 0xFFFFFFFF
                if key in ('fctiw', 'fctiwz'):
                    flags |= 16
                if key == 'mffs':
                    fpr_mask = 0
                if key in ('fctiw', 'fctiwz', 'fctid', 'fctidz'):
                    # QEMU returns the NaN pattern for every invalid conversion; the ISA saturates positive overflow to the maximum
                    x = struct.unpack('<d', struct.pack('<Q', st['fpr'][words[0] >> 11 & 31]))[0]
                    limit = 2147483646.5 if key.startswith('fctiw') else 9.2233720368547748e18
                    if x > limit:
                        fpr_mask &= ~(1 << (words[0] >> 21 & 31))
                if kind == K_FP and text.split()[0].endswith('.'):
                    flags |= 32
                if key.startswith('stfiwx'):
                    pass
            if vec_used:
                flags |= 4 | 8
                vr_mask = 0xFFFFFFFF
                if key in ('vctsxs', 'vctuxs'):
                    src = (words[0] >> 11) & 31
                    if any(struct.unpack('>f', st['vr'][src][4 * k:4 * k + 4])[0] != struct.unpack('>f', st['vr'][src][4 * k:4 * k + 4])[0] for k in range(4)):
                        flags |= 256  # the ISA sets SAT for a NaN source, QEMU does not
                if key in APPROX_VEC:
                    flags |= 128
                    # QEMU's float32_exp2/log2 are inaccurate for some arguments: use an exact reference
                    src = (words[0] >> 11) & 31
                    lanes = []
                    for k in range(4):
                        x = struct.unpack('>f', st['vr'][src][4 * k:4 * k + 4])[0]
                        try:
                            y = (2.0 ** x if key == 'vexptefp' else (math.log2(x) if x > 0 else (float('-inf') if x == 0 else float('nan'))))
                        except OverflowError:
                            y = float('inf')
                        except ValueError:
                            y = float('nan')
                        if x != x:
                            y = x
                        try:
                            lanes.append(struct.pack('>f', y))
                        except OverflowError:
                            lanes.append(struct.pack('>f', float('inf') if y > 0 else float('-inf')))
                    ex['vr'][(words[0] >> 21) & 31] = b''.join(lanes)
            out.write(struct.pack('<IIIIIII', pi, mask, low32, flags, fpr_mask, vr_mask, 0) + pack_state(st, False) + pack_state(ex, False))
            ncases += 1
            per_op_cases[key] += 1
            case_prog.append(pi)
    out.seek(4)
    out.write(struct.pack('<I', ncases))
    out.close()
    res = subprocess.run([runner, case_path], capture_output=True, text=True)
    bad = defaultdict(list)
    for line in res.stdout.splitlines():
        m = re.match(r'MISMATCH case (\d+) prog (\d+) (.*)', line)
        if m:
            bad[progs[int(m.group(2))][1].split()[0].rstrip('.')].append((int(m.group(1)), int(m.group(2)), m.group(3)))
        elif not line.startswith('RESULT'):
            print(line)
    total_bad = sum(len(v) for v in bad.values())
    print(f'{len(progs)} programs, {ncases} cases run against the reference ({sum(rejected.values())} cases the reference rejected as illegal), {total_bad} mismatching fields')
    for k in sorted(per_op_cases):
        print(f'  {k:10s} cases {per_op_cases[k]:5d}  mismatches {len(bad.get(k, []))}')
    for k, v in rejected.items():
        if k not in per_op_cases:
            print(f'  {k:10s} rejected by the reference in all {v} cases')
    for k, lst in sorted(bad.items()):
        print(f'--- {k}')
        seen = set()
        for c, p, what in lst:
            if p in seen and len(seen) >= args.show:
                continue
            seen.add(p)
            if len(seen) > args.show:
                break
            print(f'   case {c} program {p} [{progs[p][1]}] words {[hex(x) for x in progs[p][2]]}: {what}')
    return 1 if total_bad else 0


if __name__ == '__main__':
    sys.exit(main())
