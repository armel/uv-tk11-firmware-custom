#!/usr/bin/env python3
"""Frees one of the two isolated sectors that the original firmware of a TK11 left in
the middle of free room, after saving it, or puts it back.

The radio must run this port of Fusion, switched on normally: not in bootloader
mode. This is the only tool that writes to the flash. The radio itself refuses any
other sector than these two:

    0x156000    start-up logo of the original firmware
    0x0A2000    77 bytes of unknown use

    tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p /dev/cu.usbserial-XXXX 0x156000
    tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p /dev/cu.usbserial-XXXX 0x156000 \\
        --restore tk11/archive/dumps/tk11-sector-156000-<date>.bin
"""

import argparse
import glob
import os
import re
import struct
import sys

from backup_factory import (ATTEMPTS, DUMPS, WRONG_SESSION, Radio, RadioError, new_copy,
                            save_copy, serial)

SECTOR = 0x1000
READ_BLOCK = 256
WRITE_BLOCK = 128
BLANK = b"\xff" * SECTOR
TIMEOUT = 2.0               # erasing takes a moment

ERASE, WRITE = 0x073A, 0x073C
PROTECTED = 10

SECTORS = {
    0x0A2000: "77 bytes of unknown use",
    0x156000: "start-up logo of the original firmware",
}


class Editor(Radio):
    def order(self, command: int, address: int, data: bytes = b"", session: int | None = None):
        """Sends one order. Returns its status, or None without any answer."""
        session = self.session if session is None else session
        if command == ERASE:
            self.send(command, struct.pack("<II", address, session))
        else:
            self.send(command, struct.pack("<IHI", address, len(data), session) + data)
        for reply in self.receive(command + 1, TIMEOUT):
            if len(reply) == (5 if command == ERASE else 7) and struct.unpack_from("<I", reply)[0] == address:
                return reply[-1]
        return None

    def check_known(self, address: int) -> None:
        """Does this firmware know the command? Asked with a wrong session and a wrong
        address: refused twice over, so nothing can be erased."""
        for _ in range(3):
            if self.order(ERASE, address + 1, session=self.session ^ 1) is not None:
                return
        raise RadioError("the radio does not know this command: flash the current build first")

    def insist(self, command: int, address: int, data: bytes = b"") -> None:
        """Both orders can be repeated without harm: a lost answer is no problem."""
        status = None
        for _ in range(ATTEMPTS):
            status = self.order(command, address, data)
            if status == 0:
                return
            if status == WRONG_SESSION:
                self.connect()  # it was switched off and on: open the session again
        if status == PROTECTED:
            raise RadioError(f"the radio refuses to touch {address:#08x}")
        raise RadioError(f"{address:#08x} could not be {'erased' if command == ERASE else 'written'} "
                         f"({'no answer' if status is None else f'status {status}'})")

    def read_sector(self, address: int) -> bytes:
        return b"".join(self.read(a, READ_BLOCK) for a in range(address, address + SECTOR, READ_BLOCK))


def keep_copy(address: int, data: bytes) -> str:
    """Returns the path of a file with these very bytes, created if there is none."""
    for path in sorted(glob.glob(os.path.join(DUMPS, f"tk11-sector-{address:06x}-*.bin"))):
        with open(path, "rb") as file:
            if file.read() == data:
                return os.path.relpath(path)
    path = new_copy(f"tk11-sector-{address:06x}-%Y%m%d-%H%M%S.bin")
    save_copy(path, data)
    with open(path, "rb") as file:
        if file.read() != data:
            raise RadioError(f"{path} was not saved correctly, nothing erased")
    return path


def confirmed(address: int, action: str) -> bool:
    try:
        return input(f"Type {address:06x} to {action}: ").strip().lower() == f"{address:06x}"
    except (EOFError, KeyboardInterrupt):
        print()
        return False


def load(path: str, address: int) -> bytes:
    name = re.match(r"tk11-sector-([0-9a-f]{6})-", os.path.basename(path))
    if name and int(name[1], 16) != address:
        raise RadioError(f"{path} is a copy of 0x{name[1]}, not of {address:#08x}")
    with open(path, "rb") as file:
        data = file.read()
    if len(data) != SECTOR:
        raise RadioError(f"{path} does not hold one sector ({len(data)} bytes)")
    return data


def replace(radio: Editor, address: int, wanted: bytes, action: str, done: str) -> int:
    """Brings the sector to the wanted content: blank, or a saved one."""
    current = radio.read_sector(address)
    print(f"Sector {address:#08x}: {SECTOR - current.count(0xFF)} used bytes ({SECTORS[address]})")
    if current == wanted:
        print("It is already so: nothing to do")
        return 0
    if current != BLANK:
        print(f"Saved, and checked: {keep_copy(address, current)}")
    if not confirmed(address, action):
        print("Nothing changed")
        return 1

    try:
        if current != BLANK:
            radio.insist(ERASE, address)
        for i in range(0, SECTOR, WRITE_BLOCK):
            block = wanted[i:i + WRITE_BLOCK]
            if block.count(0xFF) != len(block):
                radio.insist(WRITE, address + i, block)
        if radio.read_sector(address) != wanted:
            raise RadioError("the sector does not hold what it should")
    except (KeyboardInterrupt, RadioError, OSError) as error:
        raise RadioError(f"{str(error) or 'interrupted'}. Not finished: run the same command again") from None
    print(done)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Saves then erases an isolated sector of a TK11, or puts it back.")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("address", type=lambda text: int(text, 16),
                        help="sector: " + " or ".join(f"{a:#08x}" for a in SECTORS))
    parser.add_argument("--restore", metavar="FILE", help="write this copy back instead of erasing")
    args = parser.parse_args()
    address = args.address

    try:
        if address not in SECTORS:
            raise RadioError(f"{address:#08x} is not one of the sectors that can be freed: "
                             + ", ".join(f"{a:#08x}" for a in SECTORS))
        wanted = load(args.restore, address) if args.restore else BLANK
        with serial.Serial(args.port, 38400, timeout=0.05) as port:
            radio = Editor(port)
            print(f"Radio: {radio.connect()}")
            radio.check_known(address)
            if args.restore:
                return replace(radio, address, wanted, f"write {args.restore} there",
                               "Restored: the sector holds the same bytes as the file")
            return replace(radio, address, wanted, "erase it", "Freed: the sector only holds 0xFF")
    except KeyboardInterrupt:
        print("\nfree_sector: interrupted, nothing changed", file=sys.stderr)
    except (RadioError, OSError) as error:
        print(f"\nfree_sector: {error}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
