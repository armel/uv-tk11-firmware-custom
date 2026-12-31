#!/usr/bin/env python3
"""Slots and configs of a TK11: shows them, puts a firmware in a slot, empties a slot, resets a config.

    tk11/flash/.venv/bin/python tk11/tools/slots.py
    tk11/flash/.venv/bin/python tk11/tools/slots.py --install 1 build/Fusion/f4hwn.fusion.bin
    tk11/flash/.venv/bin/python tk11/tools/slots.py --empty 1
    tk11/flash/.venv/bin/python tk11/tools/slots.py --reset-config 1

The radio must run this port of Fusion with multiboot, switched on normally: neither in its
bootloader, nor in an app. The port is found alone, or given with -p.

A slot holds a whole firmware next to the one that runs. To start it: switch the radio off, hold
MENU while switching it on, choose the slot, press MENU, then MENU again to confirm. Each slot
starts with the config of the same number: channels and settings of its own.

Slot M is a copy of the program installed over the cable; the radio makes it by itself, and it
cannot be changed from here. Nothing here touches the program that runs: a slot that was not
installed completely is refused by the radio.
"""

import argparse
import re
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.append(str(ROOT / "tk11/flash"))
import code_key
from backup_factory import ATTEMPTS, RadioError, serial
from memory_map import Survey
from flash import FlashError, Progress, built, find_port, load, say

# Same values as in App/driver/flash_layout.h and mb_flash.h
STATE_BASE = 0x0B3000
SECTOR = 0x1000
SLOTS_BASE = 0x0C9000
SLOT_SIZE = 0x30000
IMAGE_OFFSET = 0x1000
IMAGE_SIZE = 0x2F000
NAMES = "M12"
SLOT_MAGIC, STATE_MAGIC = b"FMB1", b"FMP5"

HEADER = struct.Struct("<4sHHII16s16s16x")
STATE = struct.Struct("<4s3I4B2HI")
BLOCK = 128
STATUS = {0: "ready", 1: "empty", 2: "made by a newer firmware", 3: "not complete", 4: "wrong size", 5: "damaged",
          6: "the flash did not answer", 7: "no such slot", 8: "session lost", 10: "this place holds data that is not ours",
          11: "not a program for the TK11"}
OK, EMPTY, SESSION_LOST, PROTECTED = 0, 1, 8, 10

# Shown by the screens of multiboot: a program without it cannot start another slot
MULTIBOOT = b"F4HWN MULTIBOOT"


def text(data: bytes) -> str:
    return data.split(b"\0")[0].decode("ascii", "replace")


class Slots(Survey):
    def order(self, command: int, data: bytes, number: int, seconds: float) -> int | None:
        """Sends one command, returns the status of its answer, or None without any."""
        self.send(command, data)
        for answer in self.receive(command + 1, seconds):
            if len(answer) == 2 and answer[0] == number:
                return answer[1]
        return None

    def insist(self, what: str, command: int, make, number: int, seconds: float) -> None:
        """Commands have a checksum, answers do not: ask again until the answer is clear.
        Doing the same thing twice changes nothing."""
        status = None
        for _ in range(ATTEMPTS):
            status = self.order(command, make(), number, seconds)
            if status == OK:
                return
            if status == SESSION_LOST:
                self.connect()
        if status == PROTECTED:
            raise RadioError(f"cannot {what}: this place holds data that is not ours, and nothing was erased.\n"
                             "   It is the logo of the original firmware, in slot 2, or what an earlier flash layout left.\n"
                             "   To save it and free its place, on this radio:\n"
                             "   tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p PORT --all")
        raise RadioError(f"cannot {what}: {STATUS.get(status, 'no reliable answer, check the cable')}")

    def header(self, slot: int) -> tuple:
        """What the header of a slot says, as the radio judges it: two identical answers in a row."""
        previous = None
        for _ in range(ATTEMPTS):
            self.send(0x0720, bytes([slot]))
            for answer in self.receive(0x0721, 0.5):
                if len(answer) == 2 + HEADER.size and answer[0] == slot:
                    if answer == previous:
                        _, _, _, size, crc, name, version = HEADER.unpack(answer[2:])
                        return answer[1], size, crc, text(name), text(version)
                    previous = answer
                    break
        if previous is None and slot == 0:
            raise RadioError("the firmware of this radio has no multiboot: flash the current build first.\n"
                             "   If it has it, switch the radio on normally, and leave the app that runs on it")
        raise RadioError("no reliable answer: check the cable")

    def validate(self, slot: int) -> tuple:
        """The radio computes the checksum of the whole slot: status and checksum."""
        previous = None
        for _ in range(ATTEMPTS):
            self.send(0x0726, bytes([slot]))
            for answer in self.receive(0x0727, 8.0):
                if len(answer) == 6 and answer[4] == slot:
                    if answer == previous:
                        return answer[5], struct.unpack_from("<I", answer)[0]
                    previous = answer
                    break
        raise RadioError("no reliable answer: check the cable")

    def state(self) -> tuple:
        """The slot that runs, and the config in use; None when the radio has no record of it."""
        newest = None
        for copy in (0, 1):
            raw = self.read(STATE_BASE + copy * SECTOR, STATE.size)
            magic, generation, _, _, slot, _, bank, _, _, _, check = STATE.unpack(raw)
            if magic == STATE_MAGIC and check == zlib.crc32(raw[:-4]) and (not newest or generation > newest[0]):
                newest = generation, slot, bank
        return newest[1:] if newest else (None, None)

    def show(self) -> None:
        slot, bank = self.state()
        say("📦 Slots")
        for number, name in enumerate(NAMES):
            status, size, _, title, version = self.header(number)
            if status == OK:
                status, _ = self.validate(number)
            what = (f"{title or '(no name)':<16} {version:<16} {size / 1024:6.1f} KiB" if status == OK
                    else STATUS.get(status, "unknown"))
            say(f"   {'✅' if status == OK else '▫️ ' if status == EMPTY else '⚠️ '} {name}  {what}"
                + ("   ◀️  runs" if number == slot else ""))
        say(f"⚙️  Config in use: {NAMES[bank]}" if bank is not None else "⚠️  The radio has no record of what runs")

    def write(self, slot: int, offset: int, data: bytes) -> None:
        self.insist("write", 0x0724, lambda: struct.pack("<BxIHI", slot, offset, len(data), self.session) + data, slot, 0.5)

    def install(self, slot: int, image: bytes, name: str, version: str) -> None:
        crc = zlib.crc32(image)
        say(f"🧹 Emptying slot {NAMES[slot]}...")
        self.empty(slot)
        say(f"✍️  Writing {len(image) / 1024:.1f} KiB")
        blocks = [(IMAGE_OFFSET + at, image[at:at + BLOCK]) for at in range(0, len(image), BLOCK)]
        # The bar counts in blocks of flash.py, twice as large as these
        bar = Progress(-(-len(blocks) // 2))
        for number, (offset, data) in enumerate(blocks):
            self.write(slot, offset, data)
            bar.show(number // 2 + 1 if number % 2 or number + 1 == len(blocks) else number // 2)
        bar.stop()

        # The header last: until then, the slot is empty for the radio
        header = HEADER.pack(SLOT_MAGIC, 1, 1, len(image), crc, name.encode(), version.encode())
        self.write(slot, 0, header)
        say("🔍 The radio checks what it holds...")
        status, found = self.validate(slot)
        if (status, found) != (OK, crc):
            # The answer to a write does not say which block it is about: one that comes late can
            # pass for the answer to the next block, which was lost
            say("🔧 Something is missing: comparing block by block")
            for offset, data in [*blocks, (0, header)]:
                for _ in range(ATTEMPTS):
                    if self.read(SLOTS_BASE + slot * SLOT_SIZE + offset, len(data)) == data:
                        break
                    self.write(slot, offset, data)
            status, found = self.validate(slot)
        if (status, found) != (OK, crc):
            self.empty(slot)
            raise RadioError(f"the slot is not what was sent ({STATUS.get(status, status)}). It was emptied: start again")

    def empty(self, slot: int) -> None:
        if self.state()[0] == slot:
            raise RadioError("cannot empty the running slot. Start another slot first")
        self.insist(f"empty slot {NAMES[slot]}", 0x0722, lambda: struct.pack("<BxI", slot, self.session), slot, 30.0)

    def reset_config(self, bank: int) -> None:
        self.insist(f"reset config {NAMES[bank]}", 0x0728, lambda: struct.pack("<BxI", bank, self.session), bank, 20.0)


def open_image(path: Path, one_way: bool) -> bytes:
    program = load(path, False)
    image = program.data if program.kind == "plain" else code_key.decrypt(program.data)
    say(f"📄 {path}")
    say(f"   TK11 program{built(image)}, {len(image) / 1024:.1f} KiB" + (", official firmware of Quansheng" if program.official else ""))
    if len(image) > IMAGE_SIZE:
        raise FlashError(f"It is too large for a slot: {IMAGE_SIZE // 1024} KiB at most.")
    if MULTIBOOT not in image:
        if not one_way:
            raise FlashError("This firmware has no multiboot: once started, it could not start another slot,\n"
                             "   and only the cable would bring the present one back. Add --one-way to install it anyway.\n"
                             "   It may also write its own settings over the slots and configs.")
        say("⚠️  Without multiboot: once started, only the cable brings another firmware back")
    return image


def described(path: Path, image: bytes) -> tuple:
    """Name and version shown by the radio, when they are not given."""
    parts = path.name.removesuffix(".bin").split(".")
    name = parts[1].capitalize() if parts[0] == "f4hwn" and len(parts) > 1 else path.stem
    version = re.search(rb"v\d+\.\d+\.\d+", image)
    return name, version[0].decode() if version else ""


def main() -> int:
    parser = argparse.ArgumentParser(description="Slots and configs of a TK11. Without any option, shows them.")
    parser.add_argument("-p", "--port", help="serial port of the cable (default: the only one there is)")
    what = parser.add_mutually_exclusive_group()
    what.add_argument("--install", nargs=2, metavar=("SLOT", "FILE"), help="put this firmware in a slot, 1 or 2")
    what.add_argument("--empty", metavar="SLOT", choices=list("12"), help="empty a slot, 1 or 2")
    what.add_argument("--reset-config", metavar="CONFIG", choices=list("12"),
                      help="erase the channels and settings of a config, 1 or 2")
    parser.add_argument("--name", help="with --install: name shown by the radio, 12 characters")
    parser.add_argument("--firmware-version", metavar="VERSION", help="with --install: version shown by the radio")
    parser.add_argument("--one-way", action="store_true", help="with --install: accept a firmware without multiboot")
    args = parser.parse_args()

    try:
        slot = image = None
        if args.install:
            if args.install[0] not in list("12"):
                raise FlashError("Choose slot 1 or 2. The radio takes care of slot M by itself.")
            slot, path = int(args.install[0]), Path(args.install[1])
            image = open_image(path, args.one_way)
            name, version = described(path, image)
            name, version = args.name or name, args.firmware_version or version
            if not all(value.isascii() and value.isprintable() for value in (name, version)):
                raise FlashError("Names and versions are made of plain letters, digits and signs.")
            name, version = name[:12], version[:15]
        with serial.Serial(args.port or find_port(), 38400, timeout=0.05) as port:
            radio = Slots(port)
            say(f"📻 {radio.connect()}, on {port.port}")
            radio.check_layout()
            if args.reset_config and radio.state()[1] == int(args.reset_config):
                raise RadioError(f"config {args.reset_config} is in use: choose another one on the radio first "
                                 "(menu SetCfg), or reset it there")
            radio.header(0)
            if slot:
                radio.install(slot, image, name, version)
                say(f"🎉 Slot {slot}: {name} {version}")
                say("   To start it: switch off, hold MENU while switching on, choose it, MENU, then MENU to confirm")
            elif args.empty:
                radio.empty(int(args.empty))
                say(f"🧹 Slot {args.empty} is empty")
            elif args.reset_config:
                radio.reset_config(int(args.reset_config))
                say(f"🧹 Config {args.reset_config} is blank: its next use starts with the values of a reset")
            say()
            radio.show()
        return 0
    except KeyboardInterrupt:
        print("\n❌ Interrupted. A slot that is not complete is refused by the radio: start again", file=sys.stderr)
    except (RadioError, FlashError, OSError) as error:
        print(f"\n❌ {error}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
