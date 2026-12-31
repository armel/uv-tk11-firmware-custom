#!/usr/bin/env python3
"""Tries the tools of tools/ that use the serial port against a fake TK11 (sources/sim.c)
which holds the latest full dump of the flash, after a first start of this firmware. No real radio is touched, and the tools run
in a temporary folder: nothing is added to tk11/archive/dumps.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_serial.py         (needs clang and pyserial)
    tk11/flash/.venv/bin/python tk11/archive/tests/test_serial.py logo    (only the tests named so)
"""

import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
from common import APP, ROOT, build, directory, first_start, last_dump, work_dir

SECTOR = 0x1000
LOGO, ONES = 0x156000, 0x0A2000
WORK = work_dir()
IMAGE = last_dump("flash")
REAL = first_start(IMAGE, WORK)
if REAL[LOGO:LOGO + SECTOR].count(0xFF) == SECTOR:     # dump taken after the logo was erased
    REAL = REAL[:LOGO] + last_dump("sector-156000").read_bytes() + REAL[LOGO + SECTOR:]

sys.path.insert(0, str(ROOT / "tk11/tools"))
import free_sector
from backup_factory import crc16


def sector(data: bytes, address: int) -> bytes:
    return data[address:address + SECTOR]


def without(data: bytes, address: int) -> bytes:
    return data[:address] + free_sector.BLANK + data[address + SECTOR:]


def build_radios() -> None:
    app = ["driver/py25q16.c", "driver/eeprom_compat.c", "driver/crc.c"]
    # The real RAM probe, connected to the fake RAM
    probe = (APP / "driver/ramprobe.c").read_text()
    for old, new in (('#include "driver/crc.h"', "uint16_t SimCrc(uint32_t, uint16_t);"),
                     ("extern uint8_t _end;", "#define _end (*(uint8_t *)(uintptr_t)0x20004484u) //"),
                     ("CRC_Calculate((const void *)Address, RAMPROBE_BLOCK)", "SimCrc(Address, RAMPROBE_BLOCK)")):
        assert probe.count(old) == 1, old
        probe = probe.replace(old, new)
    (WORK / "ramprobe_host.c").write_text(probe)
    extra = [str(WORK / "ramprobe_host.c")]
    build(WORK / "sim", ["sim.c", "globals.c"], app, extra)
    build(WORK / "sim-older", ["sim.c", "globals.c"], app, extra, without=["ENABLE_FEAT_F4HWN_FREE_SECTOR"])


class Case:
    """A fake radio and a tool, in a folder of their own."""

    def __init__(self, name: str, image: bytes = REAL, noise: int = 0, seed: int = 1, cut: int = 0,
                 sim: str = "sim", **env):
        self.dir = WORK / re.sub(r"\W+", "-", name)
        shutil.copytree(ROOT / "tk11/tools", self.dir / "tk11/tools", ignore=shutil.ignore_patterns("__pycache__"))
        self.dumps = self.dir / "tk11/archive/dumps"
        self.dumps.mkdir(parents=True)
        (self.dir / "image.bin").write_bytes(image)
        self.log = open(self.dir / "sim.log", "w+")
        self.process = subprocess.Popen(
            [WORK / sim, self.dir / "image.bin", str(noise), str(seed), str(cut)], cwd=self.dir,
            env={**os.environ, "RAM": "full", "IMG": str(self.dir / "after.bin"), **env},
            stdout=subprocess.PIPE, stderr=self.log, text=True)
        self.port = self.process.stdout.readline().strip()

    def tool(self, *args, answer: str = "") -> None:
        result = subprocess.run([sys.executable, "-B", f"tk11/tools/{args[0]}.py", "-p", self.port, *map(str, args[1:])],
                                cwd=self.dir, input=answer, capture_output=True, text=True)
        self.exit, self.output = result.returncode, result.stdout + result.stderr

    def stop(self) -> None:
        if self.process.poll() is None:
            self.process.send_signal(signal.SIGTERM)
        self.process.wait()
        self.after = (self.dir / "after.bin").read_bytes()
        self.log.seek(0)
        text = self.log.read()
        assert "ERROR" not in text and "runtime error" not in text, text
        summary = re.findall(r"writes=(\d+) erases=(\d+) touched=(\w+)-(\w+)", text)[-1]
        self.writes, self.erases = int(summary[0]), int(summary[1])
        self.low, self.high = int(summary[2], 16), int(summary[3], 16)

    def untouched(self) -> bool:
        return self.writes == self.erases == 0

    def only(self, address: int) -> bool:
        return address <= self.low and self.high <= address + SECTOR

    def saved(self) -> list:
        return [p.read_bytes() for p in sorted(self.dumps.glob("tk11-sector-*.bin"))]


def erase(name: str, address: int, **options):
    case = Case(name, **options)
    case.tool("free_sector", hex(address), answer=f"{address:06x}\n")
    case.stop()
    return (case.exit == 0 and "Freed" in case.output and case.after == without(REAL, address)
            and case.saved() == [sector(REAL, address)] and case.only(address) and case.writes == 0), case


def restore(name: str, address: int, image: bytes | None = None, **options):
    case = Case(name, image=without(REAL, address) if image is None else image, **options)
    path = case.dir / f"tk11-sector-{address:06x}-x.bin"
    path.write_bytes(sector(REAL, address))
    case.tool("free_sector", hex(address), "--restore", path, answer=f"{address:06x}\n")
    case.stop()
    return case.exit == 0 and "Restored" in case.output and case.after == REAL and case.only(address), case


def dump_exists():
    case = Case("dump already there")
    (case.dumps / "tk11-sector-156000-a.bin").write_bytes(sector(REAL, LOGO))
    case.tool("free_sector", hex(LOGO), answer="156000\n")
    case.stop()
    return case.exit == 0 and "tk11-sector-156000-a.bin" in case.output and len(case.saved()) == 1, case


def refuse(name: str, *args, answer: str = "156000\n", expect: str, files: dict = {}, **options):
    case = Case(name, **options)
    for file, data in files.items():
        (case.dir / file).write_bytes(data)
    case.tool("free_sector", *args, answer=answer)
    case.stop()
    return case.exit == 1 and expect in case.output and case.untouched() and case.after == REAL, case


def already_blank():
    case = Case("already blank", image=without(REAL, LOGO))
    case.tool("free_sector", hex(LOGO), answer="156000\n")
    case.stop()
    return case.exit == 0 and "nothing to do" in case.output and case.untouched() and not case.saved(), case


def chip_refuses():
    case = Case("chip refuses", ERASE="fail")
    case.tool("free_sector", hex(LOGO), answer="156000\n")
    case.stop()
    return (case.exit == 1 and "could not be erased" in case.output and case.after == REAL
            and case.saved() == [sector(REAL, LOGO)]), case


def weak_write():
    case = Case("weak bit", image=without(REAL, LOGO), WRITE="weak")
    (case.dir / "logo.bin").write_bytes(sector(REAL, LOGO))
    case.tool("free_sector", hex(LOGO), "--restore", "logo.bin", answer="156000\n")
    case.stop()
    return case.exit == 1 and "Restored" not in case.output and case.only(LOGO), case


def power_cut():
    case = Case("cut while erasing", ERASE="cut")
    case.tool("free_sector", hex(LOGO), answer="156000\n")
    case.stop()
    half = case.after
    good = case.exit == 1 and half not in (REAL, without(REAL, LOGO)) and case.saved() == [sector(REAL, LOGO)]
    good &= without(half, LOGO) == without(REAL, LOGO)
    ok, after = restore("restore after the cut", LOGO, image=half)
    return good and ok, case if not good else after


def every_sector():
    """Asks the radio to erase then to write each of the sectors it must refuse: all but 0x0A2000 and the
    zones of Fusion, and in these the ones of its settings. The others must only accept well-formed orders."""
    case, wrong = Case("every sector"), []
    port = free_sector.serial.Serial(case.port, 38400, timeout=0.05)
    radio = free_sector.Editor(port)
    radio.connect()

    def check(name, got, want):
        if got != want:
            wrong.append(f"{name}: {got} instead of {want}")

    data = bytes(range(128))
    settings = directory(REAL)[1]
    for s in [*range(512), 512, 0xFFFFF]:
        a = s * SECTOR
        if s in settings or not (a == ONES or 0x0B5000 <= a < 0x0C5000 or 0x0C9000 <= a < 0x1FC000):
            check(f"erase {a:#x}", radio.order(free_sector.ERASE, a), 10)
            check(f"write {a:#x}", radio.order(free_sector.WRITE, a, data), 10)
    for a in (LOGO, ONES):
        check("wrong session", radio.order(free_sector.ERASE, a, session=radio.session ^ 1), 8)
        check("write, wrong session", radio.order(free_sector.WRITE, a, data, session=radio.session ^ 1), 8)
        check("unaligned address", radio.order(free_sector.ERASE, a + 1), 10)
        check("goes past the sector", radio.order(free_sector.WRITE, a + SECTOR - 64, data), 10)
        check("across two pages", radio.order(free_sector.WRITE, a + 192, data), 6)
        check("empty block", radio.order(free_sector.WRITE, a, b""), 4)
        check("block too long", radio.order(free_sector.WRITE, a, bytes(129)), 4)
    radio.send(free_sector.WRITE, struct.pack("<IHI", LOGO, 128, radio.session) + bytes(64))
    check("wrong size announced", next((r[-1] for r in radio.receive(free_sector.WRITE + 1, 1)), None), 4)
    radio.send(free_sector.ERASE, struct.pack("<I", LOGO))
    check("order too short", next(radio.receive(free_sector.ERASE + 1, 0.3), None), None)
    port.close()
    case.stop()
    case.exit, case.output = 0, "\n".join(wrong)
    return not wrong and case.untouched() and case.after == REAL, case


def fusion_owns_it():
    """The sector of the logo holds settings of Fusion: nobody may touch it then."""
    image = bytearray(REAL)
    record, sectors = directory(REAL)
    image[sectors[1] * SECTOR] = 0          # its place is taken: the driver leaves the settings where they are
    struct.pack_into("<H", image, record + 8, LOGO // SECTOR)
    struct.pack_into("<H", image, record + 34, crc16(image[record:record + 34]))
    case = Case("sector of Fusion", image=bytes(image))
    case.tool("free_sector", hex(LOGO), answer="156000\n")
    case.stop()
    return case.exit == 1 and "refuses to touch" in case.output and case.untouched() and case.after == image, case


def full_dump(name: str, image: bytes = REAL, **options):
    case = Case(name, image=image, **options)
    case.tool("dump_flash")
    case.stop()
    files = list(case.dumps.glob("tk11-flash-*.bin"))
    logo = sector(image, LOGO) != free_sector.BLANK
    return (case.exit == 0 and len(files) == 1 and files[0].read_bytes() == image and case.untouched()
            and "same as the radio says for 512 of 512" in case.output
            and bool(re.search(r"0x156000 .*  start-up logo$", case.output, re.M)) == logo), case


def lying_radio():
    image = bytearray(REAL)
    image[0x150123] = 0
    image[LOGO] = 0             # not the logo any more, although it is at its place
    case = Case("lying radio", image=bytes(image), LIE="1")
    case.tool("dump_flash")
    case.stop()
    return (case.exit == 1 and "0x150000: 1 used bytes" in case.output and case.untouched()
            and bool(re.search(r"0x156000 .*  unknown$", case.output, re.M))), case


def factory(name: str, **options):
    case = Case(name, **options)
    case.tool("backup_factory")
    case.stop()
    files = list(case.dumps.glob("tk11-factory-*.bin"))
    return (case.exit == 0 and len(files) == 1 and files[0].read_bytes() == REAL[0x90000:0xA1000]
            and case.untouched()), case


def memory_map(ram: str, expect: str):
    case = Case(f"map, RAM {ram}", RAM=ram)
    case.tool("memory_map")
    if ram == "freeze":
        case.process.kill()
        case.process.wait()
        return expect in case.output, case
    case.stop()
    ours = directory(REAL)[1]
    want = "".join("F" if s in ours else "." if sector(REAL, s * SECTOR) == free_sector.BLANK else "#" for s in range(512))
    got = "".join(re.findall(r"^  0x[0-9a-f]{6}  ([.#F?]{32})$", case.output, re.M))
    return case.exit == 0 and got == want and expect in case.output and case.untouched(), case


CASES = {
    "erase the logo": lambda n: erase(n, LOGO),
    "erase 0x0A2000": lambda n: erase(n, ONES),
    "restore the logo": lambda n: restore(n, LOGO),
    "restore 0x0A2000": lambda n: restore(n, ONES),
    "restore the logo over something else": lambda n: restore(n, LOGO, image=REAL[:LOGO] + bytes(SECTOR) + REAL[LOGO + SECTOR:]),
    **{f"erase, noisy line {i}": lambda n, i=i: erase(n, LOGO, noise=1500, seed=i) for i in range(1, 4)},
    **{f"restore, noisy line {i}": lambda n, i=i: restore(n, LOGO, noise=1500, seed=i) for i in range(1, 4)},
    "radio switched off and on while restoring": lambda n: restore(n, LOGO, cut=45),
    "dump already there: no second one": lambda n: dump_exists(),
    "already blank: nothing to do": lambda n: already_blank(),
    "wrong confirmation": lambda n: refuse(n, hex(LOGO), answer="yes\n", expect="Nothing changed"),
    "no confirmation": lambda n: refuse(n, hex(LOGO), answer="", expect="Nothing changed"),
    "forbidden address": lambda n: refuse(n, "0x0C5000", expect="not one of the sectors"),
    "dump of another sector": lambda n: refuse(n, hex(LOGO), "--restore", "tk11-sector-0a2000-x.bin", expect="is a copy of",
                                                files={"tk11-sector-0a2000-x.bin": sector(REAL, ONES)}),
    "truncated dump": lambda n: refuse(n, hex(LOGO), "--restore", "x.bin", expect="does not hold one sector", files={"x.bin": bytes(4095)}),
    "older firmware": lambda n: refuse(n, hex(LOGO), expect="flash the current build first", sim="sim-older"),
    "the chip refuses to erase": lambda n: chip_refuses(),
    "a written bit does not hold": lambda n: weak_write(),
    "power cut half-way, then restore": lambda n: power_cut(),
    "sector in use by Fusion": lambda n: fusion_owns_it(),
    "the sectors that are not ours to erase are refused": lambda n: every_sector(),
    "full dump": lambda n: full_dump(n),
    "full dump, freed sector": lambda n: full_dump(n, image=without(REAL, LOGO)),
    "full dump, noisy line": lambda n: full_dump(n, noise=25000),
    "full dump, radio that is wrong": lambda n: lying_radio(),
    "factory area": lambda n: factory(n),
    "factory area, noisy line": lambda n: factory(n, noise=1500),
    "map, 128 KB of RAM": lambda n: memory_map("full", "Works and free: 110 KB"),
    "map, 64 KB of RAM": lambda n: memory_map("64k", "Works and free: 46 KB"),
    "map, mirrored RAM": lambda n: memory_map("mirror32", "mirror of a lower address"),
    "map, radio that freezes": lambda n: memory_map("freeze", "stopped answering at 0x20010000"),
}


def run(name: str) -> bool:
    start = time.monotonic()
    try:
        good, case = CASES[name](name)
        detail = "" if good else f"\n  code {case.exit}\n  " + case.output.replace("\r", "\n").strip()[-900:].replace("\n", "\n  ")
    except Exception as error:
        good, detail = False, f"\n  {type(error).__name__}: {error}"
    print(f"{'ok  ' if good else 'FAIL'} {name} ({time.monotonic() - start:.0f} s){detail}", flush=True)
    return good


if __name__ == "__main__":
    # With words as arguments: only the tests with one of them in their name
    CASES = {n: c for n, c in CASES.items() if len(sys.argv) < 2 or any(w in n for w in sys.argv[1:])}
    build_radios()
    print(f"Fake radio: {IMAGE.name}")
    with ThreadPoolExecutor(6) as pool:
        results = list(pool.map(run, CASES))
    print("ALL GOOD" if all(results) else f"{results.count(False)} FAILED", f"({len(results)} tests)")
    sys.exit(not all(results))
