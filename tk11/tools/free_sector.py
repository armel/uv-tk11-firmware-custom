#!/usr/bin/env python3
"""Frees one of the two isolated sectors that the original firmware of a TK11 left in
the middle of free room, after saving it, or puts it back. Or clears, with --all, what is
in the way in the zones of Fusion.

The radio must run this port of Fusion, switched on normally: not in bootloader
mode, nor in an app. The two sectors:

    0x156000    start-up logo of the original firmware, in slot 2
    0x0A2000    77 bytes of unknown use

    tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p /dev/cu.usbserial-XXXX 0x156000
    tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p /dev/cu.usbserial-XXXX 0x156000 \\
        --restore tk11/archive/dumps/tk11-sector-156000-<date>.bin
    tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p /dev/cu.usbserial-XXXX --all

--all is for a radio that had a firmware with another flash layout: its slots, configs and
apps are where those of today go. It lists what it found, asks, saves it, then erases it.
What this firmware uses stays: its settings, the slots and configs in use, and the apps that
are whole. The logo of the original firmware goes too, if it is still there: the list names it,
and it is always saved apart, for --restore. The radio itself refuses to erase anything else than the zones of Fusion:
never its settings, nor the data of the original firmware.
"""

import argparse
import glob
import os
import re
import struct
import sys

from backup_factory import ATTEMPTS, DUMPS, WRONG_SESSION, RadioError, new_copy, save_copy, serial
from dump_flash import read_block
from install_app import APP_POOL_BASE, Installer
from memory_map import AREAS, LOGO, LOGO_MARK, OURS, SECTOR, SECTORS_PER_ANSWER, Frozen, Survey, kb, progress, survey_flash

READ_BLOCK = 256
WRITE_BLOCK = 128
BLANK = b"\xff" * SECTOR
TIMEOUT = 2.0               # erasing takes a moment

ERASE, WRITE = 0x073A, 0x073C
PROTECTED = 10

SECTORS = {
    0x0A2000: "77 bytes of unknown use",
    LOGO: "start-up logo of the original firmware",
}

# Candidates for --all. leftovers() skips RF log sectors claimed by Fusion,
# including when logging is off. Only foreign sectors can be freed.
ZONES = [area for area in AREAS if area[2].startswith(("RX/TX log", "reserved", "free", "slots", "configs", "overlay apps"))]


class Editor(Survey):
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
        return b"".join(read_block(self, a) for a in range(address, address + SECTOR, READ_BLOCK))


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


def confirmed(word: str, action: str) -> bool:
    try:
        return input(f"Type {word} to {action}: ").strip().lower() == word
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
    if not confirmed(f"{address:06x}", action):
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


def leftovers(radio: Editor) -> list:
    """The sectors of these zones that hold something this firmware does not use."""
    announced = survey_flash(radio, radio.sizes()[0])
    pool = Installer(radio.port)
    pool.session = radio.session
    pool.survey()
    good = []
    for number, slot in enumerate(pool.apps):
        progress(f"Checking the apps: {number * 100 // len(pool.apps)} %")
        if pool.intact(slot):
            good.append(slot)
    progress("")
    kept = {APP_POOL_BASE // SECTOR + page for slot in good for page in (slot, *pool.maps[slot])}
    if good:
        print(f"Kept: {len(good)} app{'s' * (len(good) != 1)} that {'is' if len(good) == 1 else 'are'} whole")
    return [sector for start, end, _ in ZONES for sector in range(start // SECTOR, end // SECTOR)
            if announced[sector] and not announced[sector] & OURS and sector not in kept]


def save_all(radio: Editor, sectors: list) -> str:
    """One file, as a full dump has it from the first of these sectors to the last one. Those that stay in
    the radio are blank in it."""
    first, copy = sectors[0], bytearray(b"\xff" * SECTOR * (sectors[-1] + 1 - sectors[0]))
    for number, sector in enumerate(sectors):
        progress(f"Saving: {number * 100 // len(sectors)} %")
        copy[(sector - first) * SECTOR:(sector - first + 1) * SECTOR] = radio.read_sector(sector * SECTOR)
    progress("")
    path = new_copy(f"tk11-leftovers-{first * SECTOR:06x}-%Y%m%d-%H%M%S.bin")
    save_copy(path, copy)
    with open(path, "rb") as file:
        if file.read() != copy:
            raise RadioError(f"{path} was not saved correctly, nothing erased")
    return path


def clear_all(radio: Editor, save: bool) -> int:
    radio.check_layout()
    sectors = leftovers(radio)
    if not sectors:
        print("Nothing is in the way: nothing to do")
        return 0

    # An earlier build may have written a slot over it: only its content tells
    logo = radio.read_sector(LOGO) if LOGO // SECTOR in sectors else b""
    if not logo.startswith(LOGO_MARK):
        logo = b""
    others = len(sectors) - bool(logo)

    print("In the way, and not in use by this firmware:")
    for start, end, name in ZONES:
        if count := sum(start <= sector * SECTOR < end for sector in sectors):
            print(f"  {start:#08x}-{end - 1:#08x}  {kb(count * SECTOR):>7}  {name}")
    if logo:
        print(f"⚠️  {'This includes' if others else 'This is'} the {SECTORS[LOGO].upper()}, at {LOGO:#08x}: slot 2 needs its place.\n"
              "   It did not come from Fusion. It is saved in a file of its own, to put it back with --restore.")
    if others:
        print("What an earlier build put there cannot be used by this one: after this, install the slots and apps again.")
        if save:
            print(f"All is saved first, in about {len(sectors) * 2.5 / 60 + 0.5:.0f} min.")
        else:
            print(f"It will NOT be saved{', except the logo' * bool(logo)}: only with a full copy at hand, see dump_flash.py.")
    if not confirmed("all", f"{'save then ' * (save or not others)}erase these {kb(len(sectors) * SECTOR)}"
                            + ", original logo included" * bool(logo)):
        print("Nothing changed")
        return 1

    if logo:
        print(f"Original logo saved, and checked: {keep_copy(LOGO, logo)}")
    if save and others:
        print(f"Saved, and checked: {save_all(radio, sectors)}")
    try:
        for number, sector in enumerate(sectors):
            progress(f"Erasing: {number * 100 // len(sectors)} %")
            radio.insist(ERASE, sector * SECTOR)
        for first in sorted({sector - sector % SECTORS_PER_ANSWER for sector in sectors}):
            progress(f"Checking {first * SECTOR:#08x}")
            values = radio.ask(first * SECTOR)
            if bad := [first + n for n, value in enumerate(values) if value and first + n in sectors]:
                raise RadioError(f"{bad[0] * SECTOR:#08x} is not blank")
        progress("")
    except (KeyboardInterrupt, RadioError, OSError) as error:
        raise RadioError(f"{str(error) or 'interrupted'}. Not finished: run the same command again") from None
    print("Cleared. Switch the radio off, then on: it makes its copy of the program in slot M.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Saves then erases an isolated sector of a TK11, or puts it back.")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("address", type=lambda text: int(text, 16), nargs="?",
                        help="sector: " + " or ".join(f"{a:#08x}" for a in SECTORS))
    parser.add_argument("--restore", metavar="FILE", help="write this copy back instead of erasing")
    parser.add_argument("--all", action="store_true",
                        help="clear all that is in the way in the zones of Fusion, after another flash layout")
    parser.add_argument("--no-copy", action="store_true", help="with --all: do not save it first, except the logo of the original firmware")
    args = parser.parse_args()
    address = args.address
    if args.all == (address is not None) or (args.all and args.restore) or (args.no_copy and not args.all):
        parser.error("give either a sector, with or without --restore, or --all, with or without --no-copy")

    try:
        if not args.all and address not in SECTORS:
            raise RadioError(f"{address:#08x} is not one of the sectors that can be freed: "
                             + ", ".join(f"{a:#08x}" for a in SECTORS))
        wanted = load(args.restore, address) if args.restore else BLANK
        with serial.Serial(args.port, 38400, timeout=0.05) as port:
            radio = Editor(port)
            print(f"Radio: {radio.connect()}")
            radio.check_known(address or 0)
            if args.all:
                return clear_all(radio, not args.no_copy)
            if args.restore:
                return replace(radio, address, wanted, f"write {args.restore} there",
                               "Restored: the sector holds the same bytes as the file")
            return replace(radio, address, wanted, "erase it", "Freed: the sector only holds 0xFF")
    except KeyboardInterrupt:
        print("\nfree_sector: interrupted, nothing changed", file=sys.stderr)
    except Frozen:
        print("\nfree_sector: the radio stopped answering: is it still on?", file=sys.stderr)
    except (RadioError, OSError) as error:
        print(f"\nfree_sector: {error}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
