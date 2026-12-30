#!/usr/bin/env python3
"""Compares the flash of a TK11 with a full dump taken earlier, to see what changed.

The radio is only read. Its own count of used bytes is compared for all the sectors,
then every byte of the sectors in use. The program is compared with the last compiled
image, since it changes each time the radio is flashed. Much faster than a new dump.

    tk11/flash/.venv/bin/python tk11/archive/analysis/compare_radio.py -p /dev/cu.usbserial-XXXX \\
        tk11/archive/dumps/tk11-flash-<date>.bin
"""

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tk11/tools"))
sys.dont_write_bytecode = True
from backup_factory import RadioError, serial
from memory_map import OURS, SECTOR, SIZES, Frozen, Survey, progress, survey_flash

BLOCK = 256
PROGRAM, PROGRAM_END = 0x008000, 0x080000


def main() -> int:
    parser = argparse.ArgumentParser(description="Compares the flash of a TK11 with a full dump, without writing.")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("dump", type=Path)
    args = parser.parse_args()

    expected = bytearray(args.dump.read_bytes())
    if len(expected) != 0x200000:
        print("compare_radio: this file is not a full dump of 2 MB", file=sys.stderr)
        return 1
    image = (ROOT / "build/Fusion/f4hwn.fusion.bin").read_bytes()
    last = -(-(PROGRAM + len(image)) // SECTOR) * SECTOR    # end of its last sector
    expected[PROGRAM:PROGRAM + len(image)] = image

    def used(sector: int) -> int:
        return SECTOR - expected[sector * SECTOR:(sector + 1) * SECTOR].count(0xFF)

    try:
        with serial.Serial(args.port, 38400, timeout=0.05) as port:
            radio = Survey(port)
            print(f"Radio: {radio.connect()}")
            counts = survey_flash(radio, radio.ask(SIZES)[0])
            compared, changed = 0, []
            for sector, value in enumerate(counts):
                start, count = sector * SECTOR, value & ~OURS
                if count == 0 and used(sector) == 0:
                    continue
                progress(f"Reading {start:#08x}")
                bad = 0
                for a in range(start, start + SECTOR, BLOCK):
                    want = bytes(expected[a:a + BLOCK])
                    # Data damaged on the line does not turn into the right bytes:
                    # one answer is enough then. Otherwise read it twice.
                    if radio.request(a, BLOCK) != (0, want):
                        bad += sum(x != y for x, y in zip(radio.read(a, BLOCK), want))
                compared += 1
                if bad or count != used(sector):
                    changed.append((start, used(sector), count, bad, bool(value & OURS)))
            progress("")
    except Frozen:
        print("\ncompare_radio: the radio stopped answering", file=sys.stderr)
        return 1
    except (RadioError, OSError) as error:
        print(f"\ncompare_radio: {error}", file=sys.stderr)
        return 1

    print(f"{len(counts)} sectors counted, {compared} compared byte by byte, {len(changed)} changed:")
    for start, before, after, bad, ours in changed:
        note = "settings of Fusion" if ours else "end of the program" if PROGRAM <= start < last else ""
        print(f"  {start:#08x}  used bytes {before} -> {after}, {bad} bytes differ  {note}".rstrip())
    return 0


if __name__ == "__main__":
    sys.exit(main())
