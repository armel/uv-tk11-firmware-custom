#!/usr/bin/env python3
"""Checks a full dump of the flash of a TK11, and extracts the useful parts.

Without an option, only reads the file and lists what it holds. With --extract,
creates these next to the dump, never overwriting a file:
  - the isolated sectors 0x156000 (logo) and 0x0A2000, as tk11/tools/free_sector.py
    saves them;
  - the logo as a picture and the sound as a WAV file.

    python3 tk11/archive/analysis/sectors.py tk11/archive/dumps/tk11-flash-<date>.bin [--extract]
"""

import argparse
import re
import struct
import sys
import wave
import zlib
from pathlib import Path

SECTOR = 0x1000
ISOLATED = (0x156000, 0x0A2000)
NAMES = (
    (0x000000, 0x008000, "bootloader"),
    (0x008000, 0x080000, "program"),
    (0x080000, 0x090000, "original channels"),
    (0x090000, 0x0A1000, "original settings and calibration"),
    (0x0A2000, 0x0A3000, "unknown"),
    (0x0C5000, 0x0C9000, "original sound"),
    (0x156000, 0x157000, "original logo"),
    (0x1FD000, 0x1FF000, "settings, in the format of fagci's firmware"),
    (0x1FF000, 0x200000, "128 bytes written by the bootloader (message 502)"),
)


def fusion_sectors(data: bytes) -> set:
    """The "TUF4" directory and the 13 sectors it lists, see py25q16.c. The directory holds
    up to 16 records, one per page: the last valid one counts, a cancelled one has version 0."""
    for sector in range(0x0B0000 // SECTOR, 0x1FC000 // SECTOR):
        for page in range(sector * SECTOR + SECTOR - 256, sector * SECTOR - 1, -256):
            magic, version, count = struct.unpack_from("<4sHH", data, page)
            if magic == b"TUF4" and version == 1 and count == 13:
                return {sector, *struct.unpack_from("<13H", data, page + 8)}
    return set()


def show(data: bytes) -> None:
    fusion = fusion_sectors(data)
    used = [SECTOR - data[a:a + SECTOR].count(0xFF) for a in range(0, len(data), SECTOR)]
    reserved = sum(used[s] == 0 for s in fusion)
    print(f"{used.count(0)} blank sectors out of {len(used)}, {reserved} of them reserved by Fusion. The others:")
    for sector, count in enumerate(used):
        address = sector * SECTOR
        name = "data of Fusion" if sector in fusion else next(
            (n for start, end, n in NAMES if start <= address < end), "unknown")
        if count and name != "program":
            print(f"  {address:#08x}  {count:>4} bytes  {name}")


def create(path: Path, content: bytes) -> None:
    if path.exists():
        print(f"  already there, {'identical' if path.read_bytes() == content else 'DIFFERENT'}: {path}")
        return
    with open(path, "xb") as file:
        file.write(content)
    print(f"  created: {path}")


def logo_png(data: bytes, scale: int = 5) -> bytes:
    kind, mark, size = struct.unpack_from("<HHI", data, 0x156000)
    if (kind, mark, size) != (0x5A5A, 0x9ABC, 1024):
        sys.exit("no logo at 0x156000")
    pixels = data[0x156008:0x156408]    # 64 lines of 16 bytes, the last one first

    def dark(x: int, y: int) -> int:
        return pixels[(63 - y) * 16 + x // 8] >> (7 - x % 8) & 1

    def chunk(name: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))

    rows = b"".join(b"\0" + bytes(0 if dark(x // scale, y // scale) else 255 for x in range(128 * scale))
                    for y in range(64 * scale))
    header = struct.pack(">IIBBBBB", 128 * scale, 64 * scale, 8, 0, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def write_sound(data: bytes, path: Path) -> None:
    kind, mark, size = struct.unpack_from("<HHH", data, 0x0C5000)
    if (kind, mark) != (0x5A5A, 0x1234):
        sys.exit("no sound at 0x0C5000")
    if path.exists():
        print(f"  already there: {path}")
        return
    with wave.open(str(path), "wb") as file:
        file.setnchannels(1)
        file.setsampwidth(2)
        file.setframerate(8000)         # a guess: the speed is not written anywhere
        file.writeframes(data[0x0C5008:0x0C5008 + size])
    print(f"  created: {path}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Checks a full dump of the flash of a TK11.")
    parser.add_argument("dump", type=Path)
    parser.add_argument("--extract", action="store_true", help="create the extracted files next to it")
    args = parser.parse_args()

    data = args.dump.read_bytes()
    if len(data) != 0x200000:
        print("sectors: this file is not a full dump of 2 MB", file=sys.stderr)
        return 1
    show(data)

    if args.extract:
        date = re.search(r"\d{8}-\d{6}", args.dump.name)
        date = date[0] if date else "undated"
        folder = args.dump.parent
        print("Extracted:")
        for address in ISOLATED:
            create(folder / f"tk11-sector-{address:06x}-{date}.bin", data[address:address + SECTOR])
        create(folder / f"tk11-logo-{date}.png", logo_png(data))
        write_sound(data, folder / f"tk11-sound-{date}.wav")
    return 0


if __name__ == "__main__":
    sys.exit(main())
