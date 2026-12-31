#!/usr/bin/env python3
"""Slots and configs, on the simulated radio of emulator.py: the whole firmware starts, with
the program and the slots of its flash, on a radio with a 6.x bootloader (plain program) and on
one with a 5.x bootloader (encrypted program). No real radio is touched.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_multiboot.py [--full]    (needs Docker and clang)
    tk11/flash/.venv/bin/python tk11/archive/tests/test_multiboot.py --table     (CIPHER of mb_flash.c)

The power is cut in the middle of the changes of the flash: a part of them, or all with --full.
"""

import binascii
import os
import random
import struct
import sys
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
from common import ROOT, directory, first_start, last_dump, settled, work_dir
from emulator import (POWER_CUT, PROGRAM, PROGRAM_END, PROGRAM_SIZE, RESTARTED, SWITCHED_OFF, Run, build, code_key)

SECTOR = 0x1000
STATE, SLOTS, CONFIGS, LOGO = 0x0B3000, 0x0C9000, 0x159000, 0x156000
SLOT_SIZE, CONFIG_SIZE = 0x30000, 0x0B000
NAMES = "M12"
STARTING = 1
MENU = (0, "key", "MENU", 1500)


# ---- What the flash holds ----

def program(seed: int, size: int) -> bytes:
    """Looks like a program of the TK11 to the firmware and to the bootloader."""
    data = bytearray(random.Random(seed).randbytes(size))
    struct.pack_into("<2I", data, 0, 0x20005280, 0x8101)
    data[0x9C:0xA0] = code_key.MAGIC
    return bytes(data)


def install(flash: bytes, image: bytes, boot5: bool) -> bytes:
    """What an update over the cable does."""
    whole = image.ljust(PROGRAM_END - PROGRAM, b"\xff")
    # The rest of the last page is encrypted too, the pages after it stay erased
    end = -(-len(image) // 256) * 256
    code = code_key.encrypt(whole[:end]) + whole[end:] if boot5 else whole
    return flash[:PROGRAM] + code + flash[PROGRAM_END:]


def running(flash: bytes, boot5: bool, size: int) -> bytes:
    code = flash[PROGRAM:PROGRAM_END]
    return (code_key.decrypt(code) if boot5 else code)[:size]


def slot(n: int) -> int:
    return SLOTS + n * SLOT_SIZE


def config(n: int) -> int:
    return CONFIGS + n * CONFIG_SIZE


def put_slot(flash: bytes, n: int, image: bytes, name: bytes = b"Test", **wrong) -> bytes:
    fields = {"magic": b"FMB1", "version": 1, "flags": 1, "size": len(image), "crc": zlib.crc32(image), **wrong}
    header = struct.pack("<4sHHII16s16s16x", *fields.values(), name, b"v1.2.3")
    content = header.ljust(SECTOR, b"\xff") + image
    return flash[:slot(n)] + content.ljust(SLOT_SIZE, b"\xff") + flash[slot(n + 1):]


def settings_at(flash: bytes, base: int) -> bytes:
    """The settings with config M there, as the directory allows."""
    record, sectors = directory(flash)
    flash, places = bytearray(flash), [sector * SECTOR for sector in sectors[1:12]]
    content = [flash[place:place + SECTOR] for place in places]
    for place in places:
        flash[place:place + SECTOR] = b"\xff" * SECTOR
    for n, data in enumerate(content):
        flash[base + n * SECTOR:base + (n + 1) * SECTOR] = data
        struct.pack_into("<H", flash, record + 8 + 2 * n, base // SECTOR + n)
    struct.pack_into("<H", flash, record + 34, binascii.crc_hqx(bytes(flash[record:record + 34]), 0))
    return bytes(flash)


def state(flash: bytes) -> dict:
    """The newest record, checked as the firmware does."""
    names = ("magic", "generation", "size", "crc", "slot", "slot_inv", "bank", "bank_inv", "zones", "flags", "check")
    records = []
    for copy in (0, 1):
        raw = flash[STATE + copy * SECTOR:][:28]
        record = dict(zip(names, struct.unpack("<4s3I4B2HI", raw)))
        if record["magic"] == b"FMP5" and record["check"] == zlib.crc32(raw[:24]):
            assert record["slot"] ^ record["slot_inv"] == record["bank"] ^ record["bank_inv"] == 255
            records.append(record)
    return max(records, key=lambda r: r["generation"]) if records else {}


def changed(before: bytes, after: bytes) -> set:
    """Names of what differs, sector by sector."""
    zones = {"program": (PROGRAM, PROGRAM_END), "state": (STATE, STATE + 2 * SECTOR), "directory": (0x0B0000, 0x0B3000),
             **{f"slot {name}": (slot(n), slot(n + 1)) for n, name in enumerate(NAMES)},
             **{f"config {name}": (config(n), config(n + 1)) for n, name in enumerate(NAMES)}}
    found = set()
    for address in range(0, len(before), SECTOR):
        if before[address:address + SECTOR] != after[address:address + SECTOR]:
            found.add(next((name for name, (a, b) in zones.items() if a <= address < b), hex(address)))
    return found


# ---- Radios ----

FULL = "--full" in sys.argv
WORK = work_dir()
CUTS = ThreadPoolExecutor(max(2, (os.cpu_count() or 4) - 4))
FIRST, SECOND, SMALL = program(1, PROGRAM_SIZE), program(2, 0x2EF34), program(3, 0x5004)


class Radio:
    """A flash, and what the power button and the keys do with it."""

    count = 0

    def __init__(self, flash: bytes, boot5: bool):
        self.flash, self.boot5 = flash, boot5

    def copy(self, flash: bytes = None) -> "Radio":
        return Radio(flash or self.flash, self.boot5)

    def starts(self) -> bool:
        """The bootloader only starts a program with its mark; without, it waits for the cable."""
        return running(self.flash, self.boot5, 0xA0)[0x9C:] == code_key.MAGIC

    def on(self, *events, **options) -> Run:
        Radio.count += 1
        if self.boot5:
            options["CIPHER"] = "cipher"
        events = events or ((3000, "off"),)
        run = Run(WORK, self.flash, list(events), f"run{Radio.count}-{random.randrange(1 << 30)}", **options)
        assert run.crashes == 0, run.log
        self.flash, self.last = run.flash, run
        return run

    def choose(self, n: int, *more, **options) -> Run:
        """MENU held at power-on, the slot, MENU, MENU."""
        now = state(self.flash)["slot"]
        moves = [(2600 + 300 * i, "key", "DOWN") for i in range((n - now) % len(NAMES))]
        at = 2600 + 300 * len(moves)
        return self.on(MENU, *moves, (at, "shot", "list"), (at + 100, "key", "MENU"), (at + 500, "shot", "confirm"),
                       (at + 600, "key", "MENU"), *((at + t, *what) for t, *what in more), (at + 4000, "shot", "end"),
                       (at + 4100, "off"), **options)

    def runs(self, image: bytes, n: int, bank: int = None) -> None:
        """This program runs, whole, and the state says so."""
        now = state(self.flash)
        assert self.starts() and running(self.flash, self.boot5, len(image)) == image, "another program"
        assert (now["size"], now["crc"]) == (len(image), zlib.crc32(image)), now
        assert (now["slot"], now["bank"], now["flags"]) == (n, n if bank is None else bank, 0), now


def prepare(boot5: bool) -> Radio:
    """The latest dump, after a first start; FIRST came over the cable; slots 1 and 2 are full."""
    flash = first_start(last_dump("flash"), work_dir())
    # Whatever the radio did since: neither the logo, nor slots, nor configs but M
    for start, end in ((STATE, STATE + 2 * SECTOR), (slot(0), slot(3)), (config(1), config(3))):
        flash = flash[:start] + b"\xff" * (end - start) + flash[end:]
    radio = Radio(install(flash, FIRST, boot5), boot5)
    radio.on()
    radio.runs(FIRST, 0)
    radio.adopted = radio.flash
    radio.before = flash
    radio.flash = put_slot(put_slot(radio.flash, 1, SECOND), 2, SMALL)
    return radio


# ---- Tests: each takes a radio of its own ----

def first_use(radio: Radio) -> str:
    before = install(radio.before, FIRST, radio.boot5)
    assert changed(before, radio.adopted) <= {"state", "slot M", "config M"}, changed(before, radio.adopted)
    base = slot(0)
    assert radio.adopted[base:base + 16] == struct.pack("<4sHHII", b"FMB1", 1, 1, len(FIRST), zlib.crc32(FIRST))
    assert radio.adopted[base + SECTOR:base + SLOT_SIZE] == FIRST.ljust(SLOT_SIZE - SECTOR, b"\xff")
    again = radio.copy(radio.adopted)
    again.on()
    assert again.flash == radio.adopted
    return "the program that came over the cable is slot M; the next start writes nothing"


def start_slots(radio: Radio) -> str:
    for n, image in ((1, SECOND), (2, SMALL), (0, FIRST)):
        before = radio.flash
        run = radio.choose(n)
        assert run.code == RESTARTED, run.log
        assert radio.flash[PROGRAM:PROGRAM_END] == install(before, image, radio.boot5)[PROGRAM:PROGRAM_END]
        assert changed(before, radio.flash) <= {"program", "state"}, changed(before, radio.flash)
        radio.on()
        radio.runs(image, n)
        assert changed(before, radio.flash) <= {"program", "state", f"config {NAMES[n]}"}
    return "slot 1, slot 2, then slot M again: exactly what the cable would have written"


def refusals(radio: Radio) -> str:
    good = radio.flash
    k1 = bytearray(SECOND)
    struct.pack_into("<2I", k1, 0, 0x20004000, 0x080028C1)
    damaged = bytearray(good)
    damaged[slot(1) + SECTOR + 0x7777] ^= 4
    cases = {
        "damaged image": bytes(damaged),
        "program of a UV-K1": put_slot(good, 1, bytes(k1)),
        "no mark for the bootloader": put_slot(good, 1, SECOND[:0x9C] + bytes(4) + SECOND[0xA0:]),
        "not complete": put_slot(good, 1, SECOND, flags=0),
        "too big": put_slot(good, 1, SECOND, size=0x2F004),
        "empty": good[:slot(1)] + b"\xff" * SLOT_SIZE + good[slot(2):],
    }
    for name, flash in cases.items():
        case = radio.copy(flash)
        run = case.choose(1)
        assert run.code == SWITCHED_OFF and case.flash == flash, f"{name}: {run.code} {changed(flash, case.flash)}"
    return ", ".join(cases)


def no_erase(radio: Radio) -> str:
    before = radio.flash
    run = radio.choose(1, REFUSE=1)
    assert run.code == SWITCHED_OFF and radio.flash[PROGRAM:PROGRAM_END] == before[PROGRAM:PROGRAM_END]
    radio.runs(FIRST, 0)
    radio.on()
    radio.runs(FIRST, 0)
    return "a flash that refuses to be erased: the radio goes on as before"


def bad_writes(radio: Radio) -> str:
    assert radio.choose(1, WEAK=7).code == RESTARTED
    radio.on()
    radio.runs(SECOND, 1)
    return "one write in seven is lost: done again, until it reads back"


def encryption_unknown(radio: Radio) -> str:
    """The flash does not hold what the processor reads, nor its encryption by the known method."""
    before = bytearray(radio.flash)
    if not radio.boot5:
        return "(5.x only)"
    odd = bytearray((WORK / "cipher").read_bytes())
    odd[-2000 * 8 + 4] ^= 1
    (WORK / "odd").write_bytes(odd)
    case = radio.copy(bytes(before))
    run = Run(WORK, case.flash, [MENU, (2600, "key", "DOWN"), (2900, "key", "MENU"), (3300, "key", "MENU"), (6000, "off")], "odd-run", CIPHER="odd")
    assert run.code == SWITCHED_OFF, run.log
    assert changed(bytes(before), run.flash) <= {"state"} and state(run.flash)["slot"] == 0
    return "a radio with another encryption is left alone"


def power_cuts(radio: Radio) -> str:
    start = radio.flash
    whole = radio.copy()
    whole.choose(1)
    total = int(whole.last.log.split("writes=")[1].split()[0]) + int(whole.last.log.split("erases=")[1].split()[0])
    cuts = range(1, total + 1) if FULL else sorted({*range(1, 14), *range(14, total - 20, 29), *range(total - 20, total + 1)})
    seen = {"old": 0, "new": 0, "cable": 0}

    def cut(n: int) -> str:
        case = radio.copy(start)
        run = case.choose(1, CUT=n)
        assert run.code == POWER_CUT, f"cut {n}: {run.code}"
        if case.starts():
            size = len(SECOND) if state(case.flash)["flags"] and running(case.flash, case.boot5, len(SECOND)) == SECOND else 0
            image, where = (SECOND, 1) if size else (FIRST, 0)
            case.on()
            case.runs(image, where)
            return "new" if size else "old"
        # The bootloader waits for the cable: any program can be installed
        case.flash = install(case.flash, SMALL, case.boot5)
        case.on()
        now = state(case.flash)
        assert (now["slot"], now["bank"], now["flags"]) == (0, 0, 0) and now["size"] == PROGRAM_SIZE
        return "cable"

    for result in CUTS.map(cut, cuts):
        seen[result] += 1
    assert seen["old"] and seen["cable"], seen
    return f"{len(cuts)} of the {total} changes: {seen['old']} times the previous program, {seen['cable']} times the cable, {seen['new']} times the new one"


def cut_backup(radio: Radio) -> str:
    """While the program that came over the cable is copied into slot M."""
    start = install(radio.before, FIRST, radio.boot5)
    case = radio.copy(start)
    case.on()
    total = int(case.last.log.split("writes=")[1].split()[0])
    cuts = range(1, total + 1) if FULL else sorted({*range(1, 8), *range(8, total, 41), total})

    def cut(n: int) -> None:
        case = radio.copy(start)
        assert case.on(CUT=n).code == POWER_CUT
        case.on()
        case.runs(FIRST, 0)
        assert case.flash[slot(0):slot(1)] == radio.adopted[slot(0):slot(1)], f"cut {n}"

    list(CUTS.map(cut, cuts))
    return f"{len(cuts)} of the {total} changes: the next start finishes slot M"


def cable_update(radio: Radio) -> str:
    """Slot 1 runs, then another program comes over the cable."""
    radio.choose(1)
    radio.on()
    radio.runs(SECOND, 1)
    other = program(9, PROGRAM_SIZE)
    before = radio.flash = install(radio.flash, other, radio.boot5)
    radio.on()
    radio.runs(other, 0)
    assert radio.flash[slot(0) + SECTOR:][:len(other)] == other
    assert changed(before, radio.flash) <= {"state", "slot M", "config M"}
    return "it becomes slot M, with config M; slots 1 and 2 stay"


def foreign_data(radio: Radio) -> str:
    """The zones hold something of the original firmware."""
    flash = install(radio.before, FIRST, radio.boot5)
    in_m = radio.copy(flash[:slot(0) + 0x9000] + b"original" + flash[slot(0) + 0x9008:])
    before = in_m.flash
    in_m.on()
    in_m.runs(FIRST, 0)
    assert changed(before, in_m.flash) <= {"state", "config M"}
    in_state = radio.copy(flash[:STATE + 0x800] + b"original" + flash[STATE + 0x808:])
    before = in_state.flash
    in_state.on()
    assert changed(before, in_state.flash) <= {"config M"}
    in_config = radio.copy(radio.flash[:config(1) + 0x500] + b"original" + radio.flash[config(1) + 0x508:])
    before = in_config.flash
    assert in_config.choose(1).code == SWITCHED_OFF and in_config.flash == before
    # The settings had to go to the place of config 1, since theirs holds something else
    flash = bytearray(settings_at(radio.flash, config(1)))
    for start in range(config(0), config(1), SECTOR):
        flash[start:start + 8] = b"original"
    at_home = radio.copy(bytes(flash))
    assert at_home.choose(1).code == SWITCHED_OFF and at_home.flash == flash, changed(flash, at_home.flash)
    return "nothing of it is erased: slot M, state and config 1 are given up instead; nor config M in the place of config 1"


def state_lost(radio: Radio) -> str:
    radio.choose(1)
    radio.on()
    blank = radio.flash[:STATE] + b"\xff" * 2 * SECTOR + radio.flash[STATE + 2 * SECTOR:]
    case = radio.copy(blank)
    case.on()
    case.runs(SECOND, 1)
    damaged = bytearray(radio.flash)
    damaged[STATE + 9] ^= 1
    damaged[STATE + SECTOR + 9] ^= 1
    case = radio.copy(bytes(damaged))
    case.on()
    case.runs(SECOND, 1)
    return "found again from the slot that holds the running program"


def keys_at_start(radio: Radio) -> str:
    """MENU is for multiboot, EXIT leaves it; the lower side key then stands for MENU in RescueOps."""
    before = radio.flash
    run = radio.on(MENU, (3000, "shot", "list"), (3500, "key", "EXIT"), (7000, "shot", "main"), (7500, "off"))
    assert radio.flash == before and run.shots["list"] != run.shots["main"]
    radio.on((0, "key", "SIDE2", 1500), (5000, "off"))
    assert changed(before, radio.flash) == {"config M"}
    locks = [settled(flash)[config(0) + 0xA004] >> 1 & 1 for flash in (before, radio.flash)]
    assert locks == [0, 1], locks
    radio.on((0, "key", "SIDE2", 1500), (5000, "off"))
    assert not settled(radio.flash)[config(0) + 0xA004] >> 1 & 1
    return "MENU shows the slots, EXIT goes on; the lower side key locks and unlocks the menu"


def table() -> str:
    from code_key import KEYS, MODES, RULES
    lines = ["    .key  = { " + ", ".join(f"0x{key:08X}u" for key in KEYS) + " },", "    .rule = {"]
    rules = [sum((15 if m is None else m) << 4 * i for i, m in enumerate(modes)) for _, modes in RULES]
    lines += ["        " + " ".join(f"0x{r:08X}u," for r in rules[i:i + 4]) for i in range(0, 32, 4)] + ["    },", "    .bits = {"]
    bits = [sum(1 << b - 7 for b in positions) for positions, _ in RULES]
    lines += ["        " + " ".join(f"0x{b:03X}u," for b in bits[i:i + 8]) for i in range(0, 32, 8)] + ["    },"]
    modes = [key | sum(1 << 2 + i for i, on in enumerate(rest) if on) for key, *rest in MODES]
    return "\n".join([*lines, "    .mode = { " + ", ".join(f"0x{m:02X}" for m in modes) + " },"])


def main() -> int:
    if "--table" in sys.argv:
        print(table())
        return 0
    assert table() in (ROOT / "App/driver/mb_flash.c").read_text(), "CIPHER of mb_flash.c is not the one of code_key.py"
    print("  CIPHER       the same as in code_key.py")
    build(WORK)
    tests = [first_use, start_slots, refusals, no_erase, bad_writes, encryption_unknown, power_cuts, cut_backup,
             cable_update, foreign_data, state_lost, keys_at_start]

    def run(test, radio: Radio) -> tuple:
        case = radio.copy()
        case.adopted, case.before = radio.adopted, radio.before
        try:
            return True, test(case)
        except AssertionError as error:
            line = error.__traceback__
            while line.tb_next:
                line = line.tb_next
            return False, f"FAILED line {line.tb_lineno}: {error}"

    good = True
    with ThreadPoolExecutor(6) as pool:
        radios = list(pool.map(prepare, (False, True)))
        results = [[pool.submit(run, test, radio) for test in tests] for radio in radios]
        for radio, row in zip(radios, results):
            print(f"-- {'5.x' if radio.boot5 else '6.x'} bootloader")
            for test, result in zip(tests, row):
                passed, text = result.result()
                good &= passed
                print(f"  {test.__name__:18} {text}", flush=True)
    print("ALL GOOD" if good else "FAILED")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
