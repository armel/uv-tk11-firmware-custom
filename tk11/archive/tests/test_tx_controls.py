#!/usr/bin/env python3
"""Check Fusion TX controls on the simulated TK11 by tracing the BK4829 writes."""
import re

from common import directory, first_start, last_dump, work_dir
from emulator import Run, build

work = work_dir()
build(work)
flash = first_start(last_dump("flash"), work)
settings = directory(flash)[1][11] * 4096


def scenario(name, events, *, digits="145500", config=None, image=flash):
    data = bytearray(image)
    for offset, value in {0x02: 5, 0xA9: 7, 0xAA: 7, **(config or {})}.items():
        data[settings + offset] = value  # TxTOut 30s, SIDE1 short and long = 1750 Hz
    keys = [(3200 + 400 * i, "key", digit) for i, digit in enumerate(digits)]
    run = Run(work, data, [*keys, *events, (events[-1][0] + 2500, "off")], name, BUS="1")
    assert run.code == 0 and not run.crashes, name
    writes = [tuple(map(int, row)) for row in re.findall(r"bus: (\d+) ms, chip 0 (\d+)=(\d+)", run.log)]
    return [(t, r, v) for t, r, v in writes if t >= 6000]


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
    if tone:
        start = next(t for t, r, v in writes if r == 0x71 and v == 18068)
        stop = next(t for t, r, v in writes if t > start and r == 0x70 and v == 0)
        assert changes[0] <= start < stop <= changes[1], (name, start, stop)
        if name == "PTT-SIDE2":
            assert 7000 <= start < 7200 and 7600 <= stop < 7800
        elif name == "short":
            assert 950 <= stop - start <= 1050, (start, stop)


short = [(6500, "key", "SIDE1", 100)]
held = [(6500, "key", "SIDE1", 2000)]
check("short", short, [6600, 7600], tone=True)
check("held", held, [6900, 8500], tone=True)
check("PTT-SIDE2", [(6500, "key", "PTT", 1800), (7000, "key", "SIDE2", 600)], [6500, 8300], tone=True)
check("tone-refused", short, digits="222000")
check("tone-burst", [*held, (7500, "burst")], [6900, 7500], tone=True)
check("tone-timeout", [(6500, "key", "SIDE1", 32000), (39000, "shot", "released")], [6900, 36500], tone=True)
