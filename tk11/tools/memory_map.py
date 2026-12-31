#!/usr/bin/env python3
"""Shows what the memories of a TK11 hold: which 4 KB sectors of the flash are
blank, and how much RAM really works.

The radio must run this port of Fusion, switched on normally. The flash is only
read. In the RAM, each word is changed and put back at once; if the radio freezes
during that part, switch it off and on again: nothing is lost.

    tk11/flash/.venv/bin/python tk11/tools/memory_map.py -p /dev/cu.usbserial-XXXX
"""

import argparse
import struct
import sys

from backup_factory import ATTEMPTS, WRONG_SESSION, Radio, RadioError, serial

SECTOR = 0x1000
SECTORS_PER_ANSWER = 8
PER_LINE = 32

RAM_FIRST = 0x20000000
RAM_END = 0x20020000
RAM_BLOCK = 0x400

SIZES = 0xFFFFFFFF          # asks for the sizes instead of an address
FLASH_TIMEOUT = 1.5         # reading 32 KB of flash takes a moment
TIMEOUT = 0.5

OURS = 0x8000               # flags of the flash answers, see py25q16.h
READ_ERROR = 0xFFFF

# Answers for the RAM, see ramprobe.h
WORKS, IN_USE = 0, 1
RAM_RESULTS = {
    WORKS: "works",
    IN_USE: "in use by this firmware",
    2: "absent (bus fault)",
    3: "does not keep what is written",
    4: "mirror of a lower address",
}
CHANGES = "works, but something else writes to it"

# LAYOUT_VERSION in App/driver/flash_layout.h, and the text that carries it in each image, up to its end:
# layout 20 is not layout 2
LAYOUT = 2
LAYOUT_MARK = b"F4HWN TK11 LAYOUT %d\0" % LAYOUT

# The start-up logo of the original firmware, and how it starts: 1024 bytes of picture follow. An earlier
# build may have written something else there, so the address is not enough.
LOGO = 0x156000
LOGO_MARK = bytes.fromhex("5a5abc9a0004")

# Same zones as in App/driver/flash_layout.h. "Reserved": for a function that is not
# ported yet; it can only be used there if the sectors are blank.
AREAS = (
    (0x000000, 0x008000, "bootloader"),
    (0x008000, 0x037000, "running firmware"),
    (0x037000, 0x080000, "unused, erased by every update"),
    (0x080000, 0x090000, "original firmware: channels"),
    (0x090000, 0x0A1000, "original firmware: settings, calibration"),
    (0x0A1000, 0x0B0000, "left alone, next to the factory data"),
    (0x0B0000, 0x0B1000, "directory of the settings"),
    (0x0B1000, 0x0B3000, "calibration and logo of Fusion"),
    (0x0B3000, 0x0B5000, "multiboot state"),
    (0x0B5000, 0x0BD000, "reserved: RX/TX log"),
    (0x0BD000, 0x0BF000, "APRS log"),
    (0x0BF000, 0x0C0000, "reserved: workspace"),
    (0x0C0000, 0x0C5000, "free"),
    (0x0C5000, 0x0C9000, "original firmware: sound"),
    (0x0C9000, 0x159000, "slots M, 1, 2"),
    (0x159000, 0x17A000, "configs M, 1, 2"),
    (0x17A000, 0x1FB000, "overlay apps"),
    (0x1FB000, 0x1FC000, "journal of the overlay apps"),
    (0x1FC000, 0x200000, "settings of other firmware"),
)


class Frozen(Exception):
    pass


class Survey(Radio):
    def examine(self, address: int):
        """Returns the status and the values of one answer, or None without any."""
        self.send(0x0780, struct.pack("<II", address, self.session))
        for data in self.receive(0x0781, FLASH_TIMEOUT if address < RAM_FIRST else TIMEOUT):
            if len(data) < 6:
                continue
            echo, status, count = struct.unpack_from("<IBB", data)
            if echo == address and len(data) == 6 + 2 * count and (count == 0) == (status != 0):
                return status, struct.unpack_from(f"<{count}H", data, 6)
        return None

    def ask(self, address: int) -> tuple:
        """Replies have no checksum: only trust two identical ones in a row."""
        previous = None
        silent = 0
        for _ in range(ATTEMPTS):
            answer = self.examine(address)
            if answer is None:
                silent += 1
                if silent % 3 == 0:
                    self.check_alive()
                continue
            if answer != previous:
                previous = answer
                continue
            status, values = answer
            if status == 0:
                return values
            if status != WRONG_SESSION:
                raise RadioError(f"the radio cannot examine {address:#010x} (status {status})")
            self.connect()  # it was switched off and on: open the session again
            previous = None
        if silent == ATTEMPTS and address == SIZES:
            raise RadioError("the radio does not know this command: flash the current build first")
        raise RadioError(f"no reliable answer for {address:#010x}: check the cable")

    def sizes(self) -> tuple:
        """Sectors in the flash, bytes of RAM in use, version of the flash layout."""
        try:
            count, used, *layout = self.ask(SIZES)
        except Frozen:
            raise RadioError("the radio stopped answering: is it still on?") from None
        return count, used, layout[0] if layout else 1

    def check_layout(self) -> None:
        """A firmware that puts its zones elsewhere would take one thing for another."""
        layout = self.sizes()[2]
        if layout != LAYOUT:
            raise RadioError(f"the firmware of this radio has another flash layout ({layout}, not {LAYOUT}): "
                             "flash the current build first")

    def check_alive(self) -> None:
        """Tells a bad line from a radio that crashed."""
        try:
            self.connect()
        except RadioError:
            raise Frozen from None

    def ask_ram(self, address: int) -> tuple:
        """Same, for a block whose content may change from one answer to the next."""
        try:
            return self.ask(address)
        except RadioError:
            results = [a[1][0] for a in (self.examine(address) for _ in range(ATTEMPTS)) if a and a[0] == 0]
            if len(results) < ATTEMPTS // 2 or len(set(results)) != 1:
                raise
            return results[0], None


def progress(text: str) -> None:
    print(f"\r{text:<40}", end="" if text else "\r", flush=True)


def kb(size: int) -> str:
    return f"{size // 1024} KB"


def survey_flash(radio: Survey, count: int) -> list:
    sectors = []
    while len(sectors) < count:
        progress(f"Flash: {len(sectors) * 100 // count} %")
        values = radio.ask(len(sectors) * SECTOR)
        if len(values) != min(SECTORS_PER_ANSWER, count - len(sectors)):
            raise RadioError("unexpected answer about the flash")
        sectors += values
    progress("")
    return sectors


def show_flash(sectors: list, layout: int) -> None:
    def symbol(value: int) -> str:
        if value == READ_ERROR:
            return "?"
        return "F" if value & OURS else "#" if value else "."

    print(f"\nFlash: {kb(len(sectors) * SECTOR)}, one character per 4 KB sector")
    print("  . blank   # not blank   F settings of Fusion   ? cannot be read\n")
    for i in range(0, len(sectors), PER_LINE):
        print(f"  {i * SECTOR:#08x}  {''.join(map(symbol, sectors[i:i + PER_LINE]))}")

    if layout != LAYOUT:
        print(f"\n  This firmware has another flash layout ({layout}, not {LAYOUT}): its areas are not known here")
        return
    print("\n  Blank sectors, by area:")
    for start, end, name in AREAS:
        area = sectors[start // SECTOR:end // SECTOR]
        blank = area.count(0)
        print(f"  {start:#08x}-{end - 1:#08x}  {kb(blank * SECTOR):>8} of {kb(end - start):<8} {name}")


def survey_ram(radio: Survey) -> tuple[list, int | None]:
    """Returns the result of each block, and the address where the radio froze."""
    addresses = range(RAM_FIRST, RAM_END, RAM_BLOCK)
    results, checksums = [], []
    for address in addresses:
        progress(f"RAM: {address:#010x}")
        try:
            result, checksum = radio.ask_ram(address)
        except Frozen:
            progress("")
            return results, address
        results.append(RAM_RESULTS.get(result, f"unknown result {result}"))
        checksums.append(checksum)

    # A second look, seconds later: does the content stay the same? Reading the
    # flash in between runs the ROM routines, which may have variables up there.
    try:
        radio.ask(0)
    except Frozen:
        raise RadioError("the radio stopped answering between the two looks at the RAM") from None
    for i, address in enumerate(addresses):
        if results[i] != RAM_RESULTS[WORKS]:
            continue
        progress(f"RAM, second look: {address:#010x}")
        try:
            if checksums[i] is None or radio.ask_ram(address)[1] != checksums[i]:
                results[i] = CHANGES
        except Frozen:
            progress("")
            return results, address
    progress("")
    return results, None


def show_ram(results: list, used: int, frozen: int | None) -> None:
    print(f"\nRAM: this firmware uses {used} bytes, from {RAM_FIRST:#010x}\n")
    start = 0
    for i in range(1, len(results) + 1):
        if i == len(results) or results[i] != results[start]:
            first, end = RAM_FIRST + start * RAM_BLOCK, RAM_FIRST + i * RAM_BLOCK
            print(f"  {first:#010x}-{end - 1:#010x}  {kb(end - first):>7}  {results[start]}")
            start = i
    if frozen is not None:
        print(f"\n  The radio stopped answering at {frozen:#010x}. Switch it off and on again.")
    works = results.count(RAM_RESULTS[WORKS])
    print(f"\n  Works and free: {kb(works * RAM_BLOCK)}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Shows which parts of the memories of a TK11 are free.")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("--flash-only", action="store_true", help="leave the RAM alone")
    args = parser.parse_args()

    try:
        with serial.Serial(args.port, 38400, timeout=0.05) as port:
            radio = Survey(port)
            print(f"Radio: {radio.connect()}")
            try:
                count, used, layout = radio.sizes()
                show_flash(survey_flash(radio, count), layout)
            except Frozen:
                raise RadioError("the radio stopped answering: is it still on?") from None
            if not args.flash_only:
                results, frozen = survey_ram(radio)
                show_ram(results, used, frozen)
    except KeyboardInterrupt:
        print("\nmemory_map: interrupted", file=sys.stderr)
        return 1
    except (RadioError, OSError) as error:
        print(f"\nmemory_map: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
