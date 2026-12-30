#!/usr/bin/env python3
"""The LED and the light of the screen, on the simulated radio of emulator.py: nobody touches
the radio for a minute, it goes to sleep, then a key wakes it up.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_lights.py    (needs Docker and clang)

It says what the firmware asks of the pins, not what lights up on a real radio.
"""

import re
import sys

sys.dont_write_bytecode = True
import test_multiboot as mb
from common import directory
from emulator import build

SLEEP_DELAY = 0xA158 + 4            # minutes << 1, see SETTINGS_InitEEPROM()
WAKE_UP = 85000


def main() -> int:
    build(mb.WORK)
    radio = mb.prepare(False)
    flash = bytearray(radio.flash)
    flash[directory(flash)[1][1 + SLEEP_DELAY // 4096] * 4096 + SLEEP_DELAY % 4096] = 1 << 1
    radio.flash = bytes(flash)
    run = radio.on((WAKE_UP, "key", "EXIT"), (WAKE_UP + 6000, "off"), LIGHTS="1")

    changes = [tuple(map(int, found)) for found in re.findall(r"lights: (\d+) ms, LED (\d), screen (\d)", run.log)]
    at = {time: led for (time, led, _), (_, before, _) in zip(changes[1:], changes) if led != before}
    on, off = [t for t in at if at[t]], [t for t in at if not at[t]]
    good = True

    def check(what: str, right: bool) -> None:
        nonlocal good
        good &= right
        print(f"  {'ok    ' if right else 'FAILED'} {what}", flush=True)

    check(f"the LED is off until the radio sleeps (first blink after {on[0] / 1000 if on else 0:.0f} s)", bool(on) and on[0] > 60000)
    check(f"then it blinks: {len(on)} times, half a second every two seconds",
          len(on) > 5 and all(abs(b - a - 2000) < 100 for a, b in zip(on, on[1:])) and all(abs(b - a - 500) < 100 for a, b in zip(on, off)))
    check("a key puts it out", len(on) == len(off) and max(on + off, default=0) < WAKE_UP + 1000 and changes[-1][1] == 0)
    light = [(time, screen) for time, _, screen in changes]
    check("the screen is lit at the start, dark asleep, lit again after the key",
          any(screen for time, screen in light if time < 10000) and
          not any(screen for time, screen in light if on and on[0] < time < WAKE_UP) and light[-1][1] == 1)
    if not good:
        print(run.log)
    print("ALL GOOD" if good else "FAILED")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
