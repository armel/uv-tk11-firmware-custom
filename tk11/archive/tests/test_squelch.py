#!/usr/bin/env python3
"""Checks the factory squelch: the real App/driver/factory.c and the real function
RADIO_ConfigureSquelchAndOutputPower(), with the factory data of two real radios, compared with
the real function of the official firmware, which runs in the emulator; then with damaged data,
which must bring back the generic squelch.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_squelch.py       (needs clang and Docker)
"""
import random, re, struct, subprocess, sys
from common import APP, DUMPS, ROOT, build, last_dump, work_dir
sys.path.append(str(ROOT / 'tk11/archive/analysis'))
import factory_transmit
D = work_dir()
source = (APP / 'radio.c').read_text(); start = source.index('void RADIO_ConfigureSquelchAndOutputPower(VFO_Info_t')
(D / 'radio_squelch.inc').write_text(source[start:source.index('\n}\n', start) + 3])
build(D / 't', ['squelch.c'], ['driver/factory.c', 'frequencies.c'], ['-I', str(D)])
real = bytearray(last_dump('factory').read_bytes())
random.seed(3)
def run(img, q):
    (D / 'img.bin').write_bytes(img)
    out=subprocess.run([str(D / 't'), str(D / 'img.bin')],input='\n'.join(f'{f} {l}' for f,l in q),capture_output=True,text=True)
    assert out.returncode==0 and not out.stderr, out.stderr[:500]
    return [tuple(map(int,x.split())) for x in out.stdout.splitlines()]
S=struct.unpack_from('<13I',real,0x9030)       # this radio has the band plan of the official program
def expect(f,l):
    if l==0: return (0,0,0,127,127,255,255)
    b=max([i for i in range(13) if S[i]<=f] or [0]); r=struct.unpack_from('<BbBbBbBbBbBb',real,0x10000+24*b)
    return (0,)+tuple(r[2*k]+r[2*k+1]*l for k in range(6))
fr=sorted({s+d for s in S for d in (-1,0,1)}|{15000,9000000,14550000,43350000,44600625,130000000}|{random.randint(15000,130000000) for _ in range(500)})
q=[(f,l) for f in fr for l in range(10)]
res=run(real,q); bad=[(a,b,expect(*a)) for a,b in zip(q,res) if b!=expect(*a)]
print(f'real dump: {len(q)} cases, {len(bad)} wrong', bad[:3])
for f in (14550000,43350000): print(f/1e5,[r[1:] for r in run(real,[(f,l) for l in (1,5,9)])])
good = not bad
LEVELS = range(1, 9)       # level n of Fusion is level n + 1 of the official firmware
# The official bands end 100 Hz before the next one: nothing to compare in between, nor out of them
inside = [f for f in fr if (S[0] <= f <= 7600000 or S[4] <= f <= 116000000) and not any(0 < b - f <= 10 for b in S)][::4]
for name, dump in (('6.x', last_dump('flash')), ('5.x', sorted(DUMPS.glob('tk11-boot5-flash-*.bin'))[-1])):
    text = factory_transmit.run(dump, [f / 1e5 for f in inside], squelch=True); official = {}
    for f, levels in re.findall(r'squelch (\d+): (.*)', text):
        official[int(f)] = [tuple(map(int, level.split(','))) for level in levels.split()]
    q = [(f, l) for f in inside for l in LEVELS]; wrong = []
    for (f, l), (generic, *t) in zip(q, run(dump.read_bytes()[0x90000:0xA1000], q)):
        a = official[f][l]; a = (a[0], a[3], a[1], a[4], a[2], a[5])       # open, close for each of the three
        if generic or tuple(t) != a: wrong.append((f, l, t, a))
    good &= not wrong and len(official) == len(inside) > 50
    print('ok  ' if not wrong else 'FAIL', f'{name} radio: {len(q)} thresholds as the official firmware', wrong[:3])
FALL=lambda img:all(r[0]==6 and r[1:]==(42,)*6 for r in run(img,[(f,l) for f in (700000,14550000,43350000,120000000) for l in (1,5,9)])) and run(img,[(14550000,0)])[0]==(0,0,0,127,127,255,255)
def mut(fn): i=bytearray(real); fn(i); return i
def sl(a,b,v): return lambda i:i.__setitem__(slice(a,b),v)
cases={'blank flash':bytearray(b'\xff'*len(real)),'zeroed flash':bytearray(len(real)),
 'blank squelch only':mut(sl(0x10000,0x10138,b'\xff'*0x138)),'zeroed squelch only':mut(sl(0x10000,0x10138,b'\0'*0x138)),
 'one blank band':mut(sl(0x10000+24*7,0x10000+24*8,b'\xff'*24)),'negative at level 9':mut(sl(0x10000+24*5+8,0x10000+24*5+10,bytes([20,253]))),
 'open/close swapped':mut(sl(0x10000+24*8,0x10000+24*8+4,real[0x10000+24*8+2:0x10000+24*8+4]+real[0x10000+24*8:0x10000+24*8+2]))}
for n,i in cases.items(): ok = FALL(i); good &= ok; print('ok  ' if ok else 'FAIL', 'back to the generic squelch:', n)
ok = run(mut(sl(0x9030,0x9064,b'\xff'*52)),q) == run(real,q); good &= ok; print('ok  ' if ok else 'FAIL', 'a blank band plan changes nothing')
n=sum(not FALL(bytearray(random.randbytes(len(real)))) for _ in range(40)); print('random data accepted:',n,'/ 40')
good &= n == 0; print('ALL GOOD' if good else 'SOME FAILED'); sys.exit(not good)
