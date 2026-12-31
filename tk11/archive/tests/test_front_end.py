#!/usr/bin/env python3
"""Checks the band switches: the real App/driver/bk4829.c must ask of the two radio chips what
the official firmware asks to receive, whose real functions run in the emulator, and must never
switch on the supply of the transmitter without the PTT. With it: see test_transmit.py.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_front_end.py       (needs clang and Docker)
"""
import re, struct, subprocess, sys
from common import APP, DUMPS, ROOT, build, last_dump, work_dir
sys.path.append(str(ROOT / 'tk11/archive/analysis'))
import factory_transmit

D = work_dir()
source = (APP / 'driver/bk4829.c').read_text()
BUS = {'static void Bus_Write(uint32_t Chip, uint8_t Register, uint16_t Data)':
       '    if (Register == 0x33) { chips[Chip == RX1] = Data; printf(" %d:%04X", Chip == RX1, Data); }'
       '    else if (Register == 0x38 || Register == 0x39 || Register == 0x30 || Register == 0x36)'
       '        printf(" r%d-%02X=%04X", Chip == RX1, Register, Data);',
       'static uint16_t Bus_Read(uint32_t Chip, uint8_t Register)': '    return Register == 0x0D ? 0x8000 : 0;',   # nothing found
       'static void Bus_Init(void)': '', 'static uint32_t Bus_Select(uint32_t Chip)': '    return 0;',
       'static void Bus_Deselect(uint32_t Chip, uint32_t Primask)': ''}
for name, body in BUS.items():
    start = source.index(name + '\n{'); source = source[:start] + f'{name}\n{{\n{body}\n}}\n' + source[source.index('\n}\n', start) + 3:]
source = re.sub(r'__asm volatile\([^;]*?\)\s*$', '', source, flags=re.M)
(D / 'bk4829_bus.inc').write_text('#include <stdio.h>\n#include <stdint.h>\nstatic uint16_t chips[2];\n' + source)
build(D / 't', ['front_end.c'], ['driver/factory.c'], ['-I', str(D)])
(D / 'factory').write_bytes(last_dump('flash').read_bytes()[0x90000:0xA1000])

RX_ENABLE, PA_ENABLE, HERTZ = 0, 1, 100000
READY = ['init 0 0', 'tune 14550000 0', 'path 14550000 0', f'pin {RX_ENABLE} 1']
good = True


def run(*commands):
    out = subprocess.run([str(D / 't'), str(D / 'factory')], input='\n'.join([*READY, *commands]), capture_output=True, text=True)
    assert out.returncode == 0 and not out.stderr, out.stderr[:800]
    lines = out.stdout.splitlines()[len(READY):]
    return [(re.findall(r'(\d):(\w+)', line.split(' = ')[0].split(':', 1)[1]), line.split(' = ')[1]) for line in lines], out.stdout


def check(name, ok, detail=''):
    global good
    good &= bool(ok); print('ok  ' if ok else 'FAIL', name, '' if ok else detail)


MHZ = (0.153, 1, 1.79, 1.81, 7.1, 14.2, 17.99, 18.01, 27.5, 50, 75.99, 76.01, 100, 118, 136, 145.5, 173.9, 222, 279.99,
       280, 300, 400, 433.5, 446, 579.99, 580, 590, 700, 759.99, 760, 868, 1000, 1290)
text = factory_transmit.run(last_dump('flash'), MHZ); factory = {}
for part in text.split('== frequency ')[1:]:
    block = re.search(r'-- receive, VFO A\n((?:(?!--).*\n)*)', part)[1]
    last = dict(re.findall(r'(\w+) REG_33=(\w+)', block)); factory[int(part.split()[0])] = f"{last['BK4829']} {last['BK4819N']}"
assert len(factory) == len(MHZ)

rows = [(low * HERTZ, (low + 50) * HERTZ - 1, lo * HERTZ, 0xFFFFFFFF)
        for low, lo in ((580, 450), (630, 500), (680, 550), (730, 570))]
for dump in (last_dump('flash'), *DUMPS.glob('tk11-boot5-flash-*.bin')):
    values = list(struct.iter_unpack('<4I', dump.read_bytes()[0xA0358:0xA0398]))
    check('converter table in ' + dump.name, values == rows, values)

# Requested MHz and oscillator MHz, zero for direct reception.
points = [(7, 28.4), (14, 35.4), (18, 0), (579.99999, 0), (580, 450), (600, 450),
          (629.99999, 450), (630, 500), (650, 500), (679.99999, 500), (680, 550),
          (700, 550), (729.99999, 550), (730, 570), (759.99999, 570), (760, 0),
          (779.99999, 0), (800, 0), (839.99999, 0), (840, 0), (600, 450), (7, 28.4), (650, 500)]
_, everything = run(*(f'tune {round(f * HERTZ)} 0' for f, _ in points), 'sleep 0 0', 'on 0 0')
regs = [{}, {}]
wrong = []
for line, (mhz, lo) in zip(everything.splitlines()[len(READY):], points + [(650, 0), (650, 500)], strict=True):
    for chip, reg, data in re.findall(r' r(\d)-(\w+)=(\w+)', line):
        regs[int(chip)][int(reg, 16)] = int(data, 16)
    rx0, rx1 = [r[0x38] | r[0x39] << 16 for r in regs]
    target = round(abs(mhz - lo) * HERTZ)
    if (lo and (rx1 != round(lo * HERTZ) or regs[1][0x30] != 0xC1FA or regs[1][0x36] != 0xFFBF)
            or not lo and (regs[1][0x30] or regs[1][0x36])
            or not line.startswith('sleep') and rx0 != target):
        wrong.append((mhz, lo, rx0, rx1, line))
check('HF, UHF converter, boundaries, sleep and wake: both PLLs and the oscillator output', not wrong, wrong)

for name, how in (('SetFrequency alone', lambda f: [f'tune {f} 0']), ('with the choice of the path', lambda f: [f'tune {f} 0', f'path {f} 0']),
                  ('path first', lambda f: [f'path {f} 0', f'tune {f} 0'])):
    for order in (list(factory), list(factory)[::-1], sorted(factory, key=lambda f: f * 7919 % 10007)):
        wrong = []
        steps = [c for f in order for c in how(f)]; got, log = run(*steps); everything += log
        for n, f in enumerate(order):
            state = got[(n + 1) * len(how(f)) - 1][1]
            if state != factory[f]: wrong.append((f / HERTZ, state, factory[f]))
        cut = [s for writes, s in got for chip, v in writes if chip == '0' and not int(v, 16) & 0x10]
        check(f'{name}: {len(order)} frequencies as the official firmware', not wrong, wrong[:4])
        check(f'{name}: the supply of the receiver stays on', not cut, cut[:3])

got, log = run('sleep 0 0', f'pin {RX_ENABLE} 0', f'pin {RX_ENABLE} 1', 'on 0 0', 'tune 700000 0', 'path 700000 0', 'sleep 0 0', f'pin {RX_ENABLE} 0',
               f'pin {RX_ENABLE} 1', 'on 0 0'); everything += log
states = [s for _, s in got]
check('asleep, all is off; awake, all is back', states[1] == '8000 8000' and states[3] == factory[14550000]
      and states[7] == '8000 8000' and states[9] == states[5] != states[3], states)
got, log = run('path 4294967295 0', 'tune 43350000 0', 'path 43350000 0'); everything += log
check('no path: all is off', [s for _, s in got] == ['8000 8000', '8000 8000', factory[43350000]], got)
got, log = run('init 0 0'); check('a new start of the chips sets everything again', got[0][0][-2:] == [('0', '8000'), ('1', '8000')], got)

got, log = run('scan 1 0', 'poll 127 0', *['poll 1 0', 'poll 127 0'] * 4, 'tune 14550000 0'); everything += log
heard = [s for _, s in got]; B50, B145, B430 = (factory[f * HERTZ] for f in (50, 145.5, 433.5))
check('frequency search: 1.28 s per band, never twice the same', heard[1:] == [B145, B50, B50, B430, B430, B145, B145, B50, B50, B145], heard)

got, log = run(f'pin {PA_ENABLE} 1', 'write 51 65535', 'write 51 32', 'tune 43350000 0', 'path 43350000 0', *[f'pin {p} 1' for p in range(5)]); everything += log
written = [int(v, 16) for v in re.findall(r' 0:(\w{4})', everything)]
check(f'the supply of the transmitter is never switched on without the PTT ({len(written)} writes)', written and not any(v & 0x20 for v in written))
print('ALL GOOD' if good else 'SOME FAILED'); sys.exit(not good)
