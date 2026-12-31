#!/usr/bin/env python3
"""Check Fusion TX controls by tracing the simulated TK11's BK4829 writes.

Run after building Fusion, with an optional PNG filename for the LCD captures.
The mic events feed REG_64 after microphone gain, with no VOX interrupts.
"""
import re
import sys
from pathlib import Path
from struct import pack_into, unpack_from

from common import directory, first_start, last_dump, settled, work_dir
from emulator import Run, build, picture

work = work_dir()
build(work)
flash = first_start(last_dump("flash"), work)
flash = settled(Run(work, flash, [(5000, "off")], "init").flash)
shots = []
settings = directory(flash)[1][11] * 4096


def scenario(name, events, *, digits="145500", config=None, image=flash):
    data = bytearray(image)
    for offset, value in {0x02: 5, 0xA9: 7, 0xAA: 7, **(config or {})}.items():
        data[settings + offset] = value  # TxTOut 30s, SIDE1 short and long = 1750 Hz
    keys = [(3200 + 400 * i, "key", digit) for i, digit in enumerate(digits)]
    run = Run(work, data, [*keys, *events, (events[-1][0] + 2500, "off")], name, BUS="1")
    assert run.code == 0 and not run.crashes, name
    shots.extend(run.shots.values())
    writes = [tuple(map(int, row)) for row in re.findall(r"bus: (\d+) ms, chip 0 (\d+)=(\d+)", run.log)]
    return [(t, r, v) for t, r, v in writes if t >= 3000]


def check(name, events, expected=None, *, tone=False, **kwargs):
    writes = scenario(name, events, **kwargs)
    changes = []
    for t, reg, value in writes:
        if reg == 0x36 and bool(value >> 8) != bool(len(changes) % 2):
            changes.append(t)
    print(name, changes, flush=True)
    if expected is None:
        assert not changes and not any(r == 0x33 and v & 0x20 for _, r, v in writes), name
        return
    assert len(changes) == len(expected), (name, changes)
    assert all(abs(t - want) < 250 for t, want in zip(changes, expected)), (name, changes)
    if 6 in kwargs.get("config", {}):
        level = kwargs["config"][6]
        high, low = (unpack_from("<H", flash, base + 2 * level)[0] for base in (0xA0300, 0xA0318))
        assert any(r == 0x46 and v == 0x6000 | high for _, r, v in writes)
        assert any(r == 0x79 and v == 0x1800 | low for _, r, v in writes)
    if tone:
        assert any(r == 0x70 and v == 0xC200 for _, r, v in writes)
        start = next(t for t, r, v in writes if r == 0x71 and v == 18068)
        stop = next(t for t, r, v in writes if t > start and r == 0x70 and v == 0)
        assert changes[0] <= start < stop <= changes[1], (name, start, stop)
        if name == "PTT-SIDE2":
            assert 7000 <= start < 7200 and 7600 <= stop < 7800
        elif name == "short":
            assert 950 <= stop - start <= 1050, (start, stop)


# Pin the two displayed lines to different bands. Read the actual PLL when
# the PA turns on, then the first RX tune after it turns off (10 Hz units).
A, B = 14550000, 43350000
dual = bytearray(flash)
vfos = directory(flash)[1][10] * 4096
for slot, band, frequency in ((0, 2, A), (1, 5, B)):
    pack_into("<3H", dual, settings + 0x10 + 6 * slot, 1024 + band, 0, 1024 + band)
    pack_into("<II8B", dual, vfos + band * 32 + slot * 16, frequency, 0, 0, 0, 0, 0, 0x44, 0, 4, 0)


def ptt(name, events, expected, *, config=None, image=dual):
    settings_ab = {0x0A: 0, 0x0C: 0, 0xC3: 0, 0x15F: 0, **(config or {})}
    writes = scenario(name, events, digits="", config=settings_ab, image=image)
    low = frequency = 0
    keyed = False
    tunes = []
    for t, reg, value in writes:
        if reg == 0x38:
            low = value
        elif reg == 0x39:
            frequency = value << 16 | low
            assert not keyed, (name, "retuned during TX", t)
            if tunes and tunes[-1][1] is None:
                tunes[-1][1] = frequency
        elif reg == 0x36 and keyed != bool(value >> 8):
            keyed = not keyed
            if keyed:
                tunes.append([frequency, None])
    print(name, tunes, flush=True)
    assert not keyed and tunes == expected, (name, tunes, expected)
    if not expected:
        assert not any(r == 0x33 and v & 0x20 for _, r, v in writes), name


both = [(6500, "key", "PTT1", 600), (7900, "key", "PTT2", 600)]
lcd = sorted(both + [(6800, "shot", "A"), (8200, "shot", "B"), (9200, "shot", "rx")])
ptt("ptt-main-A", lcd, [[A, A], [B, A]])
# The inverted VFO badge shows A, then B, then the original A again.
badge = [screen[7 * 128 + 123:7 * 128 + 126] for screen in shots[-3:]]
assert badge[0] == badge[2] != badge[1], badge
ptt("ptt-main-B", both, [[A, B], [B, B]], config={0xC3: 1})
ptt("ptt-cross", both, [[A, B], [B, B]], config={0x0A: 1})
ptt("ptt-dual", lcd, [[A, A], [B, B]], config={0x0C: 1})
# The 3x5 TX glyphs move between the lines. Ignore the separator at bit 7.
tx = bytes.fromhex("02 3e 02 00 36 08 36")
indicators = [[bytes(b & 0x7F for b in s[i:i+7]) == tx for i in (138, 650)] for s in shots[-3:]]
assert indicators == [[True, False], [False, True], [False, False]], indicators
ptt("ptt-dual-cross", both, [[A, A], [B, A]], config={0x0A: 1, 0x0C: 1})
ptt("ptt-full", both, [[A, A], [B, B]], config={0x0C: 3})
ptt("ptt-overlap", [(6500, "key", "PTT1", 900), (6800, "key", "PTT2", 400)], [[A, A]])
ptt("ptt-bounce", [(6500, "key", "PTT1", 20), (6520, "key", "PTT2", 20)], [])
ptt("ptt-onepush", [(6500, "key", "PTT2"), (7800, "key", "PTT1")], [[B, A]], config={0x15F: 1})
ptt("ptt-serial", [(6450, "burst"), (6500, "key", "PTT2", 1200)], [])
ptt("ptt-locked", both, [], config={4: 1, 0x15A: 2})
ptt("ptt-vox", [(6500, "key", "PTT2", 600), (9000, "mic", 620), (9800, "mic", 20)],
    [[B, A], [A, A]], config={5: 1, 6: 4})
ptt("ptt-tone", [(6500, "key", "PTT2", 600), (7900, "key", "SIDE1")], [[B, A], [A, A]])

# A valid main VFO must never be used as fallback for a refused PTT2.
other = dual.copy()
other[vfos + 0xBB] = 0x10  # B is AM
ptt("ptt-refused", [(6500, "key", "PTT2", 700)], [], image=other)
ptt("ptt-retry", [(6500, "key", "PTT2"), (7900, "key", "PTT1"), (9000, "key", "PTT1")],
    [[A, A]], config={0x15F: 1}, image=other)
other[vfos + 0xBB] = 1  # B is FM with a positive repeater shift
pack_into("<I", other, vfos + 0xB4, 60000)
ptt("ptt-shift", both, [[A, A], [B + 60000, A]], image=other)
pack_into("<I", other, vfos + 0xB4, 4000000)  # B's shifted TX frequency is out of band
ptt("ptt-band", [(6500, "key", "PTT2", 700)], [], image=other)

short = [(6500, "key", "SIDE1", 100)]
held = [(6500, "key", "SIDE1", 2000)]
check("short", short, [6600, 7600], tone=True)
check("held", held, [6900, 8500], tone=True)
check("PTT-SIDE2", [(6500, "key", "PTT", 1800), (7000, "key", "SIDE2", 600)], [6500, 8300], tone=True)
check("tone-refused", short, digits="222000")
check("tone-burst", [*held, (7500, "burst")], [6900, 7500], tone=True)
check("tone-timeout", [(6500, "key", "SIDE1", 32000), (8000, "shot", "tone"), (39000, "shot", "released")],
      [6900, 36500], tone=True)
check("tone-no-sidetone", short, [6600, 7600], tone=True, config={0xE8: 0})
check("tone-serial", [(6450, "burst"), *short])

# Simulate the microphone level at REG_64. Only squelch still needs IRQs.
voice = (6500, "mic", 620)
quiet = (7600, "mic", 20)
vox = {5: 1, 6: 4}
locked = {4: 1, 0x15A: 2}
check("tone-locked", short, config=locked)
check("vox-off", [voice, quiet])
check("vox-on", [(6300, "shot", "armed"), voice, (7100, "shot", "tx"), quiet, (9000, "shot", "rx")],
      [6550, 8600], config=vox)
check("vox-glitch", [voice, (6540, "mic", 20)], config=vox)
check("vox-refused", [voice, quiet], config=vox, digits="222000")
check("vox-locked", [voice, quiet], config=vox | locked)
check("vox-in-menu", [(6100, "key", "MENU"), voice, (7300, "key", "EXIT"), quiet], config=vox)
check("vox-in-rx", [(6100, "irq", 4), voice, (7300, "irq", 8), quiet], config=vox)
check("vox-serial", [(6450, "burst"), voice, quiet], config=vox)
check("vox-burst", [voice, (7200, "burst"), quiet], [6550, 7200], config=vox)
check("vox-PTT", [voice, (7200, "key", "PTT", 2100), quiet], [6550, 9300], config=vox)
check("vox-resume", [voice, quiet, (8100, "mic", 620), (9000, "mic", 20)], [6550, 10000], config={5: 1, 6: 0})
check("vox-timeout", [voice, (38000, "mic", 620), (39300, "mic", 20), (40000, "mic", 620), (40700, "mic", 20)],
      [6550, 36500, 40100, 41700], config={5: 1, 6: 9})
check("vox-invalid", [voice, quiet], config={5: 1, 6: 10})
bad = flash[:0xA0300] + bytes(44) + flash[0xA032C:]
check("vox-no-calibration", [voice, quiet], config=vox, image=bad)
bad = flash[:0xA0320] + flash[0xA0308:0xA030A] + flash[0xA0322:]
check("vox-no-hysteresis", [voice, quiet], config=vox, image=bad)
check("vox-action", [(6100, "key", "SIDE1"), (7500, "mic", 620), (8300, "mic", 20)],
      [7600, 9300], config={5: 0, 6: 3, 0xA9: 5})
check("vox-long-7", [(6100, "key", "7", 650), (8000, "mic", 620), (8600, "mic", 20)],
      [8100, 9600], config={5: 0, 6: 1})
check("vox-noise-during-PTT", [(6200, "key", "PTT", 1100), voice, quiet], [6200, 7300], config=vox)
check("vox-idle", [(25000, "mic", 620), (25800, "mic", 20)], [25100, 26800], config=vox | {0x0B: 4})
check("vox-plan", [voice, quiet], config=vox | {0x150: 9})
check("vox-after-tone", [*short, (9000, "mic", 620), (9800, "mic", 20)], [6600, 7600, 9050, 10800], config=vox)

check("vox-irq-only", [(6500, "irq", 16), (7600, "irq", 32)], config=vox)
check("vox-below", [(6500, "mic", 260), quiet], config=vox)
check("vox-above", [(6500, "mic", 261), quiet], [6550, 8600], config=vox)
check("vox-hysteresis", [voice, (6800, "mic", 250), (8900, "mic", 239)], [6550, 9900], config=vox)
check("vox-quiet-room", [(6500, "mic", 125), quiet], [6550, 8600], config={5: 1, 6: 0})
check("vox-level-10", [(6500, "mic", 125), quiet], config={5: 1, 6: 9})
check("vox-noisy-room", [(3000, "mic", 300), (6700, "mic", 360), (7600, "mic", 390), (8500, "mic", 300)],
      [7650, 9500], config=vox)
check("vox-key-during-tx", [voice, (7100, "key", "MENU"), quiet], [6550, 7100], config=vox)
check("vox-bus-failure", [(6500, "mic", 65535), quiet], config=vox)

# The microphone setting has the same effect with VOX on as with manual PTT.
for index, gain in ((0, 3), (4, 32), (8, 63)):
    writes = scenario(f"mic-gain-{index}", [voice, quiet], config=vox | {7: index})
    assert {v for _, r, v in writes if r == 0x7D} == {0xE940 | gain}
    assert not any(v & 0x30 for _, r, v in writes if r == 0x3F)

# Radio -> VOX, select level 1, exit and restart on the same configuration.
keys = ("MENU", "UP", "UP", "UP", "MENU", "DOWN", "DOWN", "DOWN", "DOWN", "MENU", "DOWN", "MENU", "EXIT", "EXIT")
actions = [(3500 + 400 * i, "key", key) for i, key in enumerate(keys)]
actions.extend([(7750, "shot", "level"), (9500, "shot", "saved"), (10000, "off")])
menu = Run(work, flash, sorted(actions), "menu")
assert menu.code == 0 and not menu.crashes
shots.extend(menu.shots.values())
saved = settled(menu.flash)
assert saved[settings + 5:settings + 7] == bytes([1, 0]), saved[settings + 5:settings + 7]
check("restarted", [voice, quiet], [6550, 8600], image=saved)

# Watch the live level in the VOX menu without transmitting.
monitor = [(3500 + 400 * i, "key", key) for i, key in enumerate(keys[:9])]
monitor += [(7400, "mic", 34), (7800, "shot", "quiet"), (8000, "mic", 530),
            (8400, "shot", "voice"), (9300, "mic", 20), (9500, "off")]
preview = Run(work, saved, monitor, "preview", BUS="1")
shots.extend(preview.shots.values())
if len(sys.argv) > 1:
    picture(shots, Path(sys.argv[1]), 3, 3)
assert preview.shots["quiet"] != preview.shots["voice"]
assert not any(int(v) & 0x20 for v in re.findall(r"chip 0 51=(\d+)", preview.log))
