#!/usr/bin/env python3
"""The LED and the light of the screen, on the simulated radio of emulator.py: nobody touches
the radio for a minute, it goes to sleep, then a key wakes it up. Then a slot is emptied over the
cable while the screen is dimmed.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_lights.py    (needs Docker and clang)

It says what the firmware asks of the pins, not what lights up on a real radio.
"""

import re
import subprocess
import sys

sys.dont_write_bytecode = True
import test_multiboot as mb
from common import ROOT, directory, settled
from emulator import Cable, build

SLEEP_DELAY = 0xA158 + 4            # minutes << 1, see SETTINGS_InitEEPROM()
BRIGHTNESS = 0xA008                 # BLMin << 4 | BLMax
LIGHT_TIME = 0xA008 + 5             # 61: always on
ERASE = 45                          # ms for a sector, in radio.c
WAKE_UP = 85000


def changes_of(log: str) -> list:
    return [tuple(map(int, found)) for found in re.findall(r"lights: (\d+) ms, LED (\d), screen (\d)", log)]


def lit_while_erased(flash: bytes) -> tuple:
    """How long the screen is lit without a break while slot 2 is emptied, and how long its erase takes, in ms.
    Nothing dims the light here, since the timer does not run: only a firmware that asks for full brightness
    lights the screen up."""
    cable = Cable(mb.WORK, flash, "dimmed", LIGHTS="1")
    done = subprocess.run([sys.executable, "-B", ROOT / "tk11/tools/slots.py", "-p", cable.port, "--empty", "2"],
                          capture_output=True, text=True)
    after = cable.unplug()
    assert done.returncode == 0 and set(after[mb.slot(2):mb.slot(3)]) == {255}, done.stdout + done.stderr
    used = sum(set(flash[at:at + 4096]) != {255} for at in range(mb.slot(2), mb.slot(3), 4096))
    changes = [(time, screen) for time, _, screen in changes_of(cable.log)] + [(1 << 30, 0)]
    return max((end - start for (start, screen), (end, _) in zip(changes, changes[1:]) if screen), default=0), used * ERASE


def main() -> int:
    build(mb.WORK)
    radio = mb.prepare(False)
    flash = bytearray(settled(radio.flash))
    flash[directory(flash)[1][1 + SLEEP_DELAY // 4096] * 4096 + SLEEP_DELAY % 4096] = 1 << 1
    radio.flash = bytes(flash)
    run = radio.on((WAKE_UP, "key", "EXIT"), (WAKE_UP + 6000, "off"), LIGHTS="1")

    changes = changes_of(run.log)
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
    flash = bytearray(settled(mb.put_slot(radio.adopted, 2, mb.SECOND)))
    settings = directory(flash)[1][1 + BRIGHTNESS // 4096] * 4096
    flash[settings + BRIGHTNESS % 4096], flash[settings + LIGHT_TIME % 4096] = 4, 61
    lit, erase = lit_while_erased(bytes(flash))
    check(f"a dimmed screen does not blink while a slot is erased ({erase} ms)", lit >= erase > 10 * ERASE)
    if not good:
        print(run.log)
    print("ALL GOOD" if good else "FAILED")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
