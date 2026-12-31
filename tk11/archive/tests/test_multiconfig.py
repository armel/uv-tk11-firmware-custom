#!/usr/bin/env python3
"""Configs M, 1, 2 on the simulated radio of emulator.py, with the menus SetCfg, SetFnt and CpyCfg.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_multiconfig.py [--full]    (needs Docker and clang)

The power is cut in the middle of the changes of the flash: a part of them, or all with --full.
"""

import re
import sys
from concurrent.futures import ThreadPoolExecutor

sys.dont_write_bytecode = True
import test_multiboot as mb
from common import directory, features, merged, settled
from emulator import POWER_CUT, SWITCHED_OFF, build

SECTOR = 0x1000
VERSION = 0xA160
START = 3500
COPY = "ENABLE_FEAT_F4HWN_CPY_CFG" in features()


def keys(at: int, *names) -> list:
    return [(at + 400 * i, "key", name) for i, name in enumerate(names)]


def moves(target: int, now: int) -> list:
    """In a value, UP goes down: 1, M, 2, 1..."""
    return ["UP"] * ((now - target) % 3)


def set_config(radio: mb.Radio, n: int, *more, **options):
    """Menu Channels, SetCfg, the config, MENU, MENU; `more` follows, once it is in use."""
    # SetCfg is the last item in Channels unless the optional CpyCfg follows it.
    up = ["UP", "UP"] if COPY else ["UP"]
    events = keys(START, "MENU", "MENU", *up, "MENU", *moves(n, mb.state(radio.flash)["bank"]), "MENU", "MENU")
    end = events[-1][0] + 2500
    return radio.on(*events, *((end + t, *what) for t, *what in more), (end + 4000, "shot", "end"), (end + 4500, "off"), **options)


def copy_config(radio: mb.Radio, n: int, **options):
    """Menu Channels, CpyCfg, the config, MENU, MENU. The list leaves out the config in use, and starts after it."""
    now = mb.state(radio.flash)["bank"]
    others = [bank for bank in range(3) if bank != now]
    steps = (others.index(now + 1 if now < 2 else 0) - others.index(n)) % 2
    events = keys(START, "MENU", "MENU", "UP", "MENU", *["UP"] * steps, "MENU", "MENU")
    end = events[-1][0] + 3500
    return radio.on(*events, (end, "shot", "end"), (end + 200, "key", "EXIT"), (end + 600, "key", "EXIT"), (end + 2000, "off"), **options)


def content(flash: bytes, n: int) -> bytes:
    """44 KB of a config, as the firmware reads them. Those of config M are wherever the directory says."""
    places = range(mb.config(n), mb.config(n + 1), SECTOR) if n else [s * SECTOR for s in directory(flash)[1][1:12]]
    *others, vfos, settings = (flash[place:place + SECTOR] for place in places)
    return b"".join([*others, merged(vfos), merged(settings)])


def tune(at: int = 500, *digits) -> list:
    """A frequency, on the main screen: goes to the settings of the config in use."""
    return [(at + 300 * i, "key", digit) for i, digit in enumerate(digits or "144800")]


def switch(radio: mb.Radio) -> str:
    before = radio.flash
    set_config(radio, 2, *tune())
    now = mb.state(radio.flash)
    assert (now["slot"], now["bank"]) == (0, 2), now
    assert mb.changed(before, radio.flash) == {"state", "config 2"}, mb.changed(before, radio.flash)
    assert content(radio.flash, 2)[VERSION:VERSION + 2] == b"v8"
    assert (14480000).to_bytes(4, "little") in content(radio.flash, 2)
    assert (14480000).to_bytes(4, "little") not in content(radio.flash, 0)
    second = radio.flash
    radio.on()
    assert radio.flash == second and mb.state(second)["bank"] == 2
    set_config(radio, 0)
    assert mb.state(radio.flash)["bank"] == 0 and content(radio.flash, 2) == content(second, 2)
    assert mb.changed(before, radio.flash) <= {"state", "config 2", "config M"}
    return "M, 2, then M: each keeps its own frequency; config 2 stays in use after a restart"


def vox_gain(radio: mb.Radio) -> str:
    """Switch live from config 1 (high Mic, VOX 10) to M (low Mic, VOX 1)."""
    set_config(radio, 1)
    data = bytearray(settled(radio.flash))
    main = directory(data)[1][11] * SECTOR
    other = mb.config(1) + 0xA000
    data[main + 5:main + 8] = bytes([1, 0, 0])
    data[other + 5:other + 8] = bytes([1, 9, 8])
    radio.flash = bytes(data)
    run = set_config(radio, 0, BUS="1")
    assert mb.state(run.flash)["bank"] == 0
    for reg, before, after in ((0x7D, 0xE940 | 63, 0xE940 | 3),
                               (0x46, 0x6000 | 460, 0x6000 | 100),
                               (0x79, 0x1800 | 420, 0x1800 | 80)):
        values = [int(v) for v in re.findall(rf"chip 0 {reg}=(\d+)", run.log)]
        assert before in values and values[-1] == after, (reg, values)
    return "VOX thresholds and Mic gain follow the new config without a restart"


def fonts(radio: mb.Radio) -> str:
    """SetFnt is the last item in Display. Start with a blank config."""
    set_config(radio, 1)
    menu = keys(START, "MENU", "DOWN", "DOWN", "DOWN", "DOWN", "MENU", "UP", "MENU")
    at = menu[-1][0] + 300
    events = menu.copy()
    for i in range(12):
        events.append((at, "shot", str(i)))
        events.append((at + 100, "key", "DOWN" if i < 11 else "MENU"))
        at += 400
    shots = radio.on(*events, (at + 1000, "off")).shots

    # Compare only the samples, excluding the label and number of the font.
    def sample(lcd: bytes) -> tuple:
        text = lcd[4 * 128 + 50:5 * 128]
        digits = b"".join(lcd[row * 128 + 50:(row + 1) * 128] for row in (5, 6))
        return text, digits

    previews = [sample(shots[str(i)]) for i in range(12)]
    assert len({text for text, _ in previews}) == 3
    assert len({digits for _, digits in previews}) == 4
    assert len(set(previews)) == 12

    # Restart, wrap from Block / Original to Normal / Terminus, then cancel.
    at = menu[-1][0] + 300
    again = radio.on(*menu, (at, "shot", "saved"), (at + 100, "key", "DOWN"),
                     (at + 400, "shot", "first"), (at + 500, "key", "EXIT"), (at + 1500, "off"))
    assert sample(again.shots["saved"]) == previews[-1]
    assert sample(again.shots["first"]) == previews[0]
    assert content(radio.flash, 1)[0xA15B] == 11
    set_config(radio, 2)
    other = radio.on(*menu, (at, "shot", "default"), (at + 100, "off"))
    assert sample(other.shots["default"]) == previews[0]
    return "12 previews, save, restart, cancel and a separate font per config"


def same_as_first_use(radio: mb.Radio) -> str:
    """A blank config starts with the same values from the menu as at power-on."""
    menu, power = radio.copy(), radio.copy()
    set_config(menu, 1)
    power.choose(1)
    power.on()
    menu.on()
    a, b = content(menu.flash, 1), content(power.flash, 1)
    assert a[:0x9000] == b[:0x9000], [hex(i) for i in range(len(a)) if a[i] != b[i]][:20]
    return "a blank config gets the values of a reset"


def copies(radio: mb.Radio) -> str:
    before = radio.flash
    copy_config(radio, 2)
    assert content(radio.flash, 2) == content(radio.flash, 0) and mb.state(radio.flash)["bank"] == 0
    assert mb.changed(before, radio.flash) <= {"state", "config 2", "config M"}, mb.changed(before, radio.flash)
    set_config(radio, 2, *tune())
    changed = content(radio.flash, 2)
    assert (14480000).to_bytes(4, "little") in changed
    before = radio.flash
    copy_config(radio, 0)
    assert content(radio.flash, 0) == content(radio.flash, 2)
    assert mb.changed(before, radio.flash) <= {"config M", "config 2", "directory", "state"}, mb.changed(before, radio.flash)
    copy_config(radio, 1)
    assert content(radio.flash, 1) == content(radio.flash, 2)
    set_config(radio, 0)
    assert mb.state(radio.flash)["bank"] == 0
    return "M to 2, 2 to M, 2 to 1: byte for byte"


def cuts(radio: mb.Radio) -> str:
    """Config 2 was used; config M is copied onto it, and the power is cut."""
    set_config(radio, 2, *tune())
    set_config(radio, 0)
    start = radio.flash
    whole = radio.copy()
    copy_config(whole, 2)
    total = sum(int(whole.last.log.split(name)[1].split()[0]) for name in ("writes=", "erases="))
    seen = {"old": 0, "blank": 0, "whole": 0}

    def cut(n: int) -> str:
        case = radio.copy(start)
        run = copy_config(case, 2, CUT=n)
        assert run.code == POWER_CUT, f"cut {n}: {run.code}"
        assert content(case.flash, 0)[:0xA000] == content(start, 0)[:0xA000], f"cut {n}: config M changed"
        found = content(case.flash, 2)
        what = ("old" if found == content(start, 2) else "blank" if found[VERSION] == 0xFF
                else "whole" if found == content(case.flash, 0) else f"cut {n}: a mixture")
        assert what in seen, what
        set_config(case, 2)
        now = content(case.flash, 2)
        assert mb.state(case.flash)["bank"] == 2 and now[VERSION:VERSION + 2] == b"v8", f"cut {n}"
        assert ((14480000).to_bytes(4, "little") in now) == (what == "old"), f"cut {n}: {what}"
        return what

    chosen = range(1, total + 1) if mb.FULL else sorted({*range(1, 8), *range(8, total - 8, 5), *range(total - 8, total + 1)})
    for result in mb.CUTS.map(cut, chosen):
        seen[result] += 1
    assert seen["blank"], seen
    return f"{len(chosen)} of the {total} changes: {seen['blank']} times blank, {seen['old']} times the old one, {seen['whole']} times whole"


def foreign_data(radio: mb.Radio) -> str:
    at = mb.config(2) + 0x7123
    radio.flash = radio.flash[:at] + b"original" + radio.flash[at + 8:]
    before = radio.flash
    assert set_config(radio, 2).code == SWITCHED_OFF
    assert mb.state(radio.flash)["bank"] == 0 and mb.changed(before, radio.flash) <= {"config M"}
    if COPY:
        copy_config(radio, 2)
        assert mb.changed(before, radio.flash) <= {"config M"}
    return "a config whose place holds something else is refused, and nothing is erased"


def with_slots(radio: mb.Radio) -> str:
    radio.choose(1)
    radio.on()
    radio.runs(mb.SECOND, 1)
    set_config(radio, 0)
    radio.runs(mb.SECOND, 1, bank=0)
    radio.on()
    radio.runs(mb.SECOND, 1, bank=0)
    radio.choose(2)
    radio.on()
    radio.runs(mb.SMALL, 2)
    return "slot 1 can use config M; a slot always starts with its own config"


def main() -> int:
    build(mb.WORK)
    radios = [mb.prepare(False), mb.prepare(True)]
    good = True

    def run(test, radio) -> tuple:
        try:
            return True, test(radio.copy())
        except AssertionError as error:
            line = error.__traceback__
            while line.tb_next:
                line = line.tb_next
            return False, f"FAILED line {line.tb_lineno}: {error}"

    with ThreadPoolExecutor(5) as pool:
        cases = [switch, same_as_first_use, foreign_data]
        if "ENABLE_VOX" in features():
            cases.append(vox_gain)
        if "ENABLE_FEAT_F4HWN_SET_FNT" in features():
            cases.append(fonts)
        if COPY:
            cases.extend([copies, cuts])
        else:
            print("  CpyCfg disabled in this build. Use -DENABLE_FEAT_F4HWN_CPY_CFG=ON for copy and power-cut tests.")
        tests = [(test, radios[0]) for test in cases] + [(with_slots, radios[1])]
        for (test, _), result in zip(tests, [pool.submit(run, *each) for each in tests]):
            passed, text = result.result()
            good &= passed
            print(f"  {test.__name__:18} {text}", flush=True)
    print("ALL GOOD" if good else "FAILED")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
