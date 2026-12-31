#!/usr/bin/env python3
"""Copies the whole flash of a TK11 to a file, and checks on the computer, byte by
byte, which 4 KB sectors are really blank.

The radio must run this port of Fusion, switched on normally: not in bootloader
mode. Nothing is written to the radio. The file holds the bootloader, the channels
and the settings: keep it to yourself.

    tk11/flash/.venv/bin/python tk11/tools/dump_flash.py -p /dev/cu.usbserial-XXXX
"""

import argparse
import os
import sys
import time

from backup_factory import RadioError, new_copy, save_copy, serial
from memory_map import (LOGO, LOGO_MARK, OURS, READ_ERROR, SECTOR, Frozen, Survey, kb, progress,
                        show_flash, survey_flash)

BLOCK = 256
ERASED = b"\xff"

# Left by the original firmware where this one looks for blank sectors
KNOWN = {
    0x0C5000: "sound", 0x0C6000: "sound", 0x0C7000: "sound", 0x0C8000: "sound",
    LOGO: "start-up logo",
}


def read_block(radio: Survey, address: int) -> bytes:
    # Data damaged on the line does not turn into 256 erased bytes: believe that
    # answer at once. Anything else must come twice, see Radio.read().
    if radio.request(address, BLOCK) == (0, ERASED * BLOCK):
        return ERASED * BLOCK
    return radio.read(address, BLOCK)


def read_flash(radio: Survey, size: int) -> bytearray:
    data = bytearray()
    start = time.monotonic()
    while len(data) < size:
        data += read_block(radio, len(data))
        if len(data) % SECTOR == 0:
            left = (time.monotonic() - start) * (size - len(data)) / len(data)
            progress(f"Reading: {len(data) * 100 // size} %, {left / 60:.0f} min left")
    progress("")
    return data


def used_bytes(data: bytes) -> int:
    return len(data) - data.count(ERASED)


def compare(radio: Survey, data: bytearray, announced: list) -> list:
    """Counts the used bytes of each sector in the copy, and returns the sectors
    where the radio says something else, after a second try."""
    different = []
    for sector, value in enumerate(announced):
        start, end = sector * SECTOR, (sector + 1) * SECTOR
        if value != READ_ERROR and used_bytes(data[start:end]) == value & ~OURS:
            continue
        # A damaged answer, or settings saved in the meantime
        data[start:end] = b"".join(radio.read(a, BLOCK) for a in range(start, end, BLOCK))
        value = announced[sector] = radio.ask(start - start % (8 * SECTOR))[sector % 8]
        if value == READ_ERROR or used_bytes(data[start:end]) != value & ~OURS:
            different.append(sector)
    return different


def report(data: bytes, announced: list, different: list) -> None:
    blank = [s for s, value in enumerate(announced) if value == 0]
    empty = [s for s in blank if used_bytes(data[s * SECTOR:(s + 1) * SECTOR]) == 0]
    print(f"\nChecked on the computer: {len(empty)} of the {len(blank)} sectors shown as blank "
          "only hold 0xFF")
    print(f"Number of used bytes: same as the radio says for {len(announced) - len(different)} "
          f"of {len(announced)} sectors")
    for s in different:
        print(f"  {s * SECTOR:#08x}: {used_bytes(data[s * SECTOR:(s + 1) * SECTOR])} used bytes in the copy")

    print("\nNot blank, outside the known areas:")
    for s in range(0x0A1000 // SECTOR, 0x1FC000 // SECTOR):
        count = used_bytes(data[s * SECTOR:(s + 1) * SECTOR])
        if count and not announced[s] & OURS:
            note = KNOWN.get(s * SECTOR, "unknown")
            if s * SECTOR == LOGO and not data.startswith(LOGO_MARK, LOGO):
                note = "unknown"
            print(f"  {s * SECTOR:#08x}  {count:>4} used bytes  {note}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Copies the flash of a TK11 and checks its blank sectors.")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("-o", "--output", default=new_copy("tk11-flash-%Y%m%d-%H%M%S.bin"),
                        help="file to create (default: %(default)s)")
    args = parser.parse_args()

    if os.path.exists(args.output):
        print(f"dump_flash: {args.output} already exists", file=sys.stderr)
        return 1

    try:
        with serial.Serial(args.port, 38400, timeout=0.05) as port:
            radio = Survey(port)
            print(f"Radio: {radio.connect()}")
            count, _, layout = radio.sizes()
            if radio.request(0, BLOCK) == (4, b""):
                raise RadioError("this firmware only reads the factory data: flash the current build first")
            announced = survey_flash(radio, count)
            show_flash(announced, layout)
            print(f"\nCopying {kb(count * SECTOR)}: about a quarter of an hour. The screen may go dark.")
            data = read_flash(radio, count * SECTOR)
            different = compare(radio, data, announced)
    except KeyboardInterrupt:
        print("\ndump_flash: interrupted, nothing saved", file=sys.stderr)
        return 1
    except Frozen:
        print("\ndump_flash: the radio stopped answering, nothing saved", file=sys.stderr)
        return 1
    except (RadioError, OSError) as error:
        print(f"\ndump_flash: {error}", file=sys.stderr)
        return 1

    save_copy(args.output, data)
    print(f"Saved: {args.output} ({len(data)} bytes)")
    report(data, announced, different)
    return 1 if different else 0


if __name__ == "__main__":
    sys.exit(main())
