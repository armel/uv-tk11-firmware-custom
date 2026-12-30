#!/usr/bin/env python3
"""Compares the full dumps of two TK11: bootloader, factory data, use of the sectors.

Only reads the files. The bootloader of a 5.x radio is decrypted first, see tk11/tools/code_key.py.
The output shows no factory value, but keep it private like the dumps.

    python3 tk11/archive/analysis/compare_dumps.py <first dump> <second dump>
"""

import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.dont_write_bytecode = True
sys.path[:0] = [str(ROOT / "tk11/tools"), str(ROOT / "tk11/archive/analysis")]
import code_key
from sectors import NAMES, SECTOR, fusion_sectors

MAGIC = struct.pack("<I", 0xB0BEBDC9)


def bootloader(dump: bytes) -> tuple:
    """The bootloader in plain form, and whether the dump holds it encrypted."""
    raw = dump[:code_key.BASE]
    if raw[0x9C:0xA0] == MAGIC:
        return raw, False
    # The rule only depends on address bits that repeat below 0x8000
    return code_key.decrypt(raw, base=0), True


def ranges(first: bytes, second: bytes, start: int, end: int, step: int = 16) -> list:
    """Areas that differ, as (start, end), in steps of 16 bytes."""
    found = []
    for a in range(start, end, step):
        if first[a:a + step] != second[a:a + step]:
            if found and found[-1][1] == a:
                found[-1][1] = a + step
            else:
                found.append([a, a + step])
    return found


def show_bootloader(name: str, dump: bytes) -> bytes:
    plain, encrypted = bootloader(dump)
    good = plain[0x9C:0xA0] == MAGIC and struct.unpack_from("<I", plain)[0] >> 16 == 0x2000
    version = re.search(rb"\d\.\d\d\.\d\d", plain)
    # Encrypted or not, what follows the code is the same filling repeated
    size = len(plain.rstrip(plain[-1:]))
    print(f"{name}: {'encrypted' if encrypted else 'plain'}, {'understood' if good else 'NOT understood'}, "
          f"version {version[0].decode() if version else '?'}, {size} bytes")
    return plain


def main() -> int:
    if len(sys.argv) != 3:
        print(f"usage: {sys.argv[0]} FIRST SECOND", file=sys.stderr)
        return 2
    dumps = [Path(name).read_bytes() for name in sys.argv[1:]]
    if any(len(dump) != 0x200000 for dump in dumps):
        print("compare_dumps: these are not full dumps (2 MB)", file=sys.stderr)
        return 1

    print("Bootloader")
    boots = [show_bootloader(f"  {name}", dump) for name, dump in zip(("first", "second"), dumps)]
    same = sum(a == b for a, b in zip(*boots))
    print(f"  same bytes at the same place: {same} of {len(boots[0])}")

    print("Factory data, 0x090000 to 0x0A0FFF")
    for start, end in ranges(*dumps, 0x090000, 0x0A1000):
        print(f"  different: {start:#08x} to {end - 1:#08x}")

    print("Sectors used in only one of them")
    fusion = [fusion_sectors(dump) for dump in dumps]
    for sector in range(0x080000 // SECTOR, 0x200000 // SECTOR):
        a = sector * SECTOR
        used = [dump[a:a + SECTOR].count(0xFF) < SECTOR for dump in dumps]
        if used[0] != used[1]:
            name = "data of Fusion" if any(sector in f for f in fusion) else next(
                (n for start, end, n in NAMES if start <= a < end), "unknown")
            print(f"  {a:#08x}  {'first' if used[0] else 'second'}  {name}")
    print(f"Sectors of Fusion: {'the same' if fusion[0] == fusion[1] else 'different'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
