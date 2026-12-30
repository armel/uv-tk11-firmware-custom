#!/usr/bin/env python3
"""Runs the machine code of Core/Src/ramprobe.S, taken from the last compiled firmware, in a
small emulator: the probe must survive a RAM that is absent, mirrored or refuses writes,
and put everything back as it was.

    python3 tk11/archive/tests/test_ram_probe.py     (needs arm-none-eabi-objdump)
"""
import re, subprocess, sys
from pathlib import Path
elf = sys.argv[1] if len(sys.argv) > 1 else str(Path(__file__).resolve().parents[3] / 'build/Fusion/f4hwn.fusion.elf')
dis = subprocess.run(['arm-none-eabi-objdump','-d','-M','force-thumb',elf],capture_output=True,text=True).stdout
sym, code, lit, name = {}, {}, {}, None
for l in dis.splitlines():
    if m := re.match(r'([0-9a-f]+) <(\w+)>:', l): name = m[2]; sym[name] = int(m[1],16); continue
    if name not in ('RAMPROBE_CanRead','RAMPROBE_Exchange','HardFault_Handler'): continue
    if m := re.match(r'\s*([0-9a-f]+):\t([0-9a-f ]+?)\s*\t(\S+)\s*(.*)', l):
        a, n = int(m[1],16), len(m[2].replace(' ',''))//2; op = m[3]; args = m[4].split('@')[0].strip(); com = m[4]
        if op == '.word': lit[a] = int(args,16)
        else: code[a] = (n, op.replace('.w','').replace('.n',''), args, com)
STATE = next(int(l.split()[0],16) for l in subprocess.run(['arm-none-eabi-nm',elf],capture_output=True,text=True).stdout.splitlines() if l.endswith(' RAMPROBE_State'))
M = 0xFFFFFFFF
R = {f'r{i}':i for i in range(13)} | {'ip':12,'sp':13,'lr':14,'pc':15}
class Fault(Exception): pass
class CPU:
    def __init__(s, ram, imprecise=False):
        s.ram, s.mem, s.r, s.primask, s.n, s.z, s.sys, s.hard, s.imp, s.unmasked, s.log = ram, {}, [0]*16, 0, 0, 0, {0xE000ED28:0,0xE000ED2C:0}, 0, imprecise, 0, []
        s.pend = False; s.depth = 0
    def cell(s, a):
        c = s.ram(a)
        if c is None: raise Fault
        return c
    def rd(s, a):
        if a in s.sys: return s.sys[a]
        assert a % 4 == 0
        if a in lit: return lit[a]
        c = s.cell(a)
        return 0 if c == 'rom' else s.mem.get(c, (c * 2654435761) & M)
    def wr(s, a, v):
        if a in s.sys: s.sys[a] &= ~v & M; return
        try: c = s.cell(a)
        except Fault:
            if s.imp: s.pend = True; return
            raise
        if c != 'rom': s.mem[c] = v & M
    def enter(s, pc, imprecise):
        assert s.primask, 'fault with interrupts on'
        s.hard += 1; assert s.depth == 0, 'lockup'; s.depth = 1
        s.sys[0xE000ED28] |= 0x400 if imprecise else 0x8200; s.sys[0xE000ED2C] |= 1<<30
        s.r[13] -= 32; f = [*s.r[0:4], s.r[12], s.r[14], pc, (s.n<<31)|(s.z<<30)]
        for i, v in enumerate(f): s.wr(s.r[13]+4*i, v)
        s.r[14] = 0xFFFFFFF9; s.r[15] = sym['HardFault_Handler']
    def leave(s):
        f = [s.rd(s.r[13]+4*i) for i in range(8)]; s.r[13] += 32
        s.r[0:4] = f[0:4]; s.r[12], s.r[14], s.r[15] = f[4:7]; s.n, s.z = f[7]>>31, f[7]>>30&1; s.depth = 0
    def flags(s, v): s.n, s.z = v>>31&1, int(v & M == 0)
    def call(s, fn, *a):
        s.r[13] = SP; s.r[0:4] = (list(a)+[0]*4)[:4]; s.r[14] = 0xDEAC; s.r[15] = sym[fn]; keep = list(range(0x11,0x19)); s.r[4:12] = keep; steps = 0
        while s.r[15] != 0xDEAC:
            steps += 1; assert steps < 400, 'hang'
            if s.pend and not s.depth: s.pend = False; s.enter(s.r[15], True); continue
            pc = s.r[15]; n, op, x, com = code[pc]; nxt = pc + n; r = s.r
            reg = lambda t: r[R[t]]
            mem = re.match(r'(\w+), \[(\w+)(?:, #(\d+))?\]', x)
            try:
                if op in ('ldr','str'):
                    if mem[2] == 'pc': r[R[mem[1]]] = lit[int(re.search(r'@ \(?([0-9a-f]+) <', com)[1],16)]
                    else:
                        ad = (reg(mem[2]) + int(mem[3] or 0)) & M
                        if op == 'ldr': r[R[mem[1]]] = s.rd(ad)
                        else: s.wr(ad, reg(mem[1]))
                elif op == 'mrs': r[12] = s.primask
                elif op == 'msr': s.primask = r[12]
                elif op == 'cpsid': s.primask = 1
                elif op == 'dsb': pass
                elif op == 'movs': d, v = x.split(', '); r[R[d]] = int(v[1:]); s.flags(r[R[d]])
                elif op in ('subs','adds'):
                    d, v = x.split(', '); r[R[d]] = (reg(d) + (int(v[1:]) if op == 'adds' else -int(v[1:]))) & M; s.flags(r[R[d]])
                elif op == 'clz': d, v = x.split(', '); r[R[d]] = 32 - reg(v).bit_length()
                elif op in ('lsls','lsrs'):
                    d, v, k = x.split(', '); r[R[d]] = (reg(v) << int(k[1:]) if op == 'lsls' else reg(v) >> int(k[1:])) & M; s.flags(r[R[d]])
                elif op == 'cbz': d, t = x.split(', ',1); nxt = int(t.split()[0],16) if reg(d) == 0 else nxt
                elif op == 'bmi': nxt = int(x.split()[0],16) if s.n else nxt
                elif op == 'b': nxt = int(x.split()[0],16)
                elif op == 'bx':
                    if r[14] == 0xFFFFFFF9: s.leave(); continue
                    nxt = r[14] & ~1
                elif op == 'stmdb':
                    for i, q in enumerate((4,5,6,7,8,14)): s.wr(r[13]-24+4*i, r[q])
                    r[13] -= 24
                elif op == 'ldmia':
                    v = [s.rd(r[13]+4*i) for i in range(6)]; r[13] += 24; r[4:9] = v[:5]; nxt = v[5]
                else: raise SystemExit(f'unknown {op} {x}')
            except Fault: s.enter(pc, False); continue
            r[15] = nxt
        assert s.r[13] == SP and s.r[4:12] == keep and s.primask == s.pm0, 'registers not preserved'
        return s.r[0]
B = 0x20000000; SP = 0x20001F00
def size(n): return lambda a: a - B if 0 <= a - B < n else None
def mirror(n): return lambda a: (a - B) % n if 0 <= a - B < 0x20000 else None
def rom(n): return lambda a: a - B if 0 <= a - B < n else ('rom' if 0 <= a - B < 0x20000 else None)
OUT = 0x20001000
def go(what, ram, addr, other, want_read, want_ok, want_seen=None, imp=False, pm=0):
    c = CPU(ram, imp); c.primask = c.pm0 = pm; c.mem[STATE - B] = 0
    before = [c.rd(a) for a in (addr, other)] if want_read else None
    stack = {k: c.mem.get(k) for k in range(0x1E00, 0x1F00, 4)}
    rd = c.call('RAMPROBE_CanRead', addr); ok = c.call('RAMPROBE_Exchange', addr, other, 0x12345678, OUT)
    seen = [c.rd(OUT + 4*i) for i in range(3)]
    good = rd == want_read and ok == want_ok and c.mem[STATE - B] == 0
    pushed = dict(zip(range(SP-24, SP, 4), [*range(0x11, 0x16), 0xDEAC]))
    if before: good &= [c.rd(a) for a in (addr, other)] == ([pushed[other]]*2 if other in pushed else before)
    if want_seen: good &= want_seen(seen)
    print('ok  ' if good else 'FAIL', what, '' if good else (rd, ok, [hex(x) for x in seen], c.mem[STATE-B])); return good
P = 0x12345678; g = []
X, O = 0x20010000, 0x20000000
for pm in (0, 1):
    g.append(go(f'exists, primask={pm}', size(0x20000), X, O, 1, 1, lambda s: s[2] == P and s[0] == s[1] != P, pm=pm))
    g.append(go(f'absent, primask={pm}', size(0x8000), X, O, 0, 0, pm=pm))
g.append(go('last word', size(0x8000), 0x20007FFC, 0x20003FFC, 1, 1, lambda s: s[2] == P))
g.append(go('first absent word', size(0x8000), 0x20008000, 0x20000000, 0, 0))
g.append(go('mirror', mirror(0x8000), X, O, 1, 1, lambda s: s[0] != P and s[1] == P == s[2]))
g.append(go('mirror of the state variable', mirror(0x8000), STATE + 0x8000, STATE, 1, 1, lambda s: s[1] == P))
n = 0
for a in range(0x20001E00, 0x20001F40, 4): 
    import io, contextlib
    with contextlib.redirect_stdout(io.StringIO()) as t: r = go(f'stack {a:#x}', mirror(0x8000), a + 0x8000, a, 1, 1, lambda s: s[1] == P)
    n += r; 
    if not r: print(t.getvalue(), end='')
g.append(n == 80); print('ok  ' if n == 80 else 'FAIL', f'mirror of {n}/80 stack words')
g.append(go('ignores writes', rom(0x8000), X, O, 1, 1, lambda s: s[2] == 0))
wo = lambda a: a - B if 0 <= a - B < 0x8000 else None
class RO(CPU): pass
for imp in (False, True):   # readable, but writes raise a fault (precise or not)
    c = CPU(size(0x20000), imp); c.pm0 = 0; c.mem[STATE-B] = 0; w = c.wr
    def wr(a, v, c=c, w=w, imp=imp):
        if a == X:
            if imp: c.pend = True; return
            raise Fault
        w(a, v)
    c.wr = wr; r = c.call('RAMPROBE_Exchange', X, O, P, OUT); good = r == 0 and c.mem[STATE-B] == 0 and c.hard == 2
    g.append(good); print('ok  ' if good else 'FAIL', f'write fault, {"im" if imp else ""}precise, handler ran {c.hard} times')
c = CPU(size(0x20000)); c.mem[STATE-B] = 0; c.pm0 = 0; c.primask = 1; c.r[13] = SP
c.enter(0x9000, False)
try:
    c2 = 0
    while c2 < 50: n_, op, x, com = code[c.r[15]]; c2 += 1; c.r[15] = {'ldr': c.r[15]+n_, 'cbz': int(x.split()[1],16) if op=='cbz' else 0, 'b': c.r[15]}[op]
    good = code[c.r[15]][1] == 'b'
except KeyError: good = False
g.append(good); print('ok  ' if good else 'FAIL', 'real crash outside the probe: stops as before')
print('ALL GOOD' if all(g) else 'SOME FAILED'); sys.exit(not all(g))
