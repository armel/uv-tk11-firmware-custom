#!/usr/bin/env python3
"""Writes a program into a Quansheng TK11, through its bootloader.

    tk11/flash/flash-firmware.sh Fusion          (starts this tool with the right file)
    tk11/flash/.venv/bin/python tk11/flash/flash.py -f build/Fusion/f4hwn.fusion.bin

It takes an image of this project, or an official .bin file of Quansheng, and reads the
version of the bootloader: the 4.x and 5.x ones need an encrypted program (see
tk11/tools/code_key.py), the 6.x to 8.x ones a plain one. 5.x and 6.x were tried on real
radios. It converts the image when it can, and sends nothing when the file does not suit
the radio.

What the bootloader does was read in the copies of its code that dump_flash.py made. The
versions 5.00.01 and 6.00.01 are the same but for their number:

  - it announces itself, then waits for a connection, which gives it one of 16 AES keys;
  - block 0 erases the program, and each block must follow the one before. It refuses any
    other, then ignores all of them until the next connection;
  - each block is decrypted with the end of the one before. Sending one twice would write
    a damaged program: when an answer is lost, everything starts again from block 0.

A 4.00.03 speaks an older protocol, described by troilus, who flashed a radio with it
(https://github.com/armel/uv-tk11-firmware-custom/issues/1): a shorter connection, without a
key, and blocks that are not encrypted again. Which other 4.x speak it is not known. So a 4.x
is asked in both ways, and a connection changes nothing in the radio.

The bootloader is never written: a radio that was interrupted only has to be flashed again.
"""

import argparse
import os
import random
import re
import struct
import sys
import time
from dataclasses import dataclass
from pathlib import Path

try:
    import serial
    from Crypto.Cipher import AES, DES
    from serial.tools import list_ports
except ImportError as error:
    sys.exit(f"❌ {error}. Start tk11/flash/flash-firmware.sh, which installs what is missing.")

ROOT = Path(__file__).resolve().parents[2]
sys.path.append(str(ROOT / "tk11/tools"))
import code_key
from backup_factory import crc16, xor
from memory_map import LAYOUT_MARK
from boot_version import frames
from check_image import check

BAUD = 38400
BLOCK = 256
TRIES = 3                   # of the whole program
ERASING = 20                # seconds: block 0 waits for the end of it
WANTED = {4: "encrypted", 5: "encrypted", 6: "plain", 7: "plain", 8: "plain"}

# Messages: the type, the length of the rest, then the rest
READY, CONNECT, CONNECTED, DATA, WRITTEN, RESTART = 504, 528, 530, 505, 506, 1501

# The older protocol of some 4.x bootloaders
OLDER_MARK = struct.pack("<I", 0x1234)
OLDER_KNOWN = "4.00.03"     # was flashed with it: no need for an answer to the connection

# In the bootloader, at 0x3AF0: AES key, then what the random code of the radio is combined with
KEYS = [bytes.fromhex(line) for line in (
    "e16e0d29e0c83418987f9433f5ff620e14b7a2be0223e259b2066d8886977e36",
    "a8ef4f917688c5c1487f2a6a811e554d32c860dfce65ca302ec534aa5f88884b",
    "1357cc24d138a57799dd0eec5b9a18f9fb149d4c45e7d7a95aa64bc22765a8c0",
    "67ec7c38cefa9edb38bb89b58986eb1a2f9a34bcec302bc6c5b6bc552c166dc9",
    "734dd8ac84c0c422cbca28fec88564734bfe35582436578014e970ed8dab9ea0",
    "97a387567b234b55c921cd82f65f0087e8ab4e0e344cb5a0b1e7db7a05d468c3",
    "08ea3a7dc8a6e961b7061f7e52ec8e6d5f6f2ecd835d760b5c1e78f0be1a8787",
    "4fd9d7243916543c23ad995937e4bb7ca10be7032960c6d5dcbdc6b4ecfbe31a",
    "7f67480570ba5254d7cee59ca2a483b596858cdf59454a5fa84faa3663748b8d",
    "4e324c565e32be8a6aaf26d9ff37ee873d680b15a6274c72bc3313a183f1372b",
    "a1d6c61c8c5c2281dc7e371ca3c3f168925eb778232e8b4b1f06a582498b2149",
    "11e065ed3f9e8b96bae61f79a7d8a3178b67978471fbd371dcf44ed92f56562d",
    "f0240e02ed5da965539d815306f2d34bc6116bd5bea38673746205ee534d589f",
    "c4636958e1830f23c6d9ce15b2ddc35a5b7237ddb9c5290e15519018ceacba76",
    "bf9862d680f948195f5c90545e1d85788172ea14916b606855ff2aabe52e993c",
    "b0d93af7761a50cacb966eb8a805bcbb916c50fb9e480693b155b2e555cb780a",
)]

# The official .bin files
OFFICIAL_KEY, OFFICIAL_START = bytes.fromhex("cc1a41dd919d3044"), bytes.fromhex("857dcc6d32096162")


class FlashError(Exception):
    pass


class Interrupted(Exception):
    """The bootloader lost the thread: it needs a new connection, and the program from its start."""


@dataclass
class Program:
    data: bytes
    kind: str | None        # "plain", "encrypted", or None: not a program of the TK11
    title: str
    official: bool = False


# ---------------------------------------------
# What is shown
# ---------------------------------------------
def say(text: str = "") -> None:
    print(text, flush=True)


class Progress:
    """A bar that moves in a terminal, one line every 10 % elsewhere."""
    WIDTH = 30

    def __init__(self, total: int):
        self.total, self.start, self.moving, self.shown = total, time.monotonic(), sys.stdout.isatty(), -1

    def show(self, done: int) -> None:
        percent, spent = done * 100 // self.total, time.monotonic() - self.start
        if not self.moving:
            if percent // 10 > self.shown:
                self.shown = percent // 10
                say(f"   {percent:3d} %  block {done}/{self.total}")
            return
        full = done * self.WIDTH // self.total
        left = round(spent * (self.total - done) / done) if done else 0
        end = f"{done * BLOCK / 1024 / spent:4.1f} KiB/s   ⏱️  {left // 60}:{left % 60:02d} left" if done else "🧹 erasing the old one..."
        if done == self.total:
            end = f"✅ {round(spent) // 60}:{round(spent) % 60:02d}"
        print(f"\r   [{'█' * full}{'░' * (self.WIDTH - full)}] {percent:3d} %  {done:4d}/{self.total}   {end}\033[K", end="", flush=True)

    def stop(self) -> None:
        if self.moving:
            print(flush=True)


# ---------------------------------------------
# The file
# ---------------------------------------------
def official(data: bytes) -> bytes | None:
    """The program inside an official .bin file, or None if this is not one."""
    if len(data) % 8 or len(data) < 0x200:
        return None
    data = DES.new(OFFICIAL_KEY, DES.MODE_CBC, OFFICIAL_START).decrypt(data)
    extra = data[-1]
    if not 1 <= extra <= 8 or data[-extra:] != bytes([extra]) * extra:
        return None
    data = data[:-extra]
    if crc16(data[:-2]) != struct.unpack("<H", data[-2:])[0]:
        return None
    # 32 bytes in the header and 16 after it are not a part of the program
    return data[:0x80] + data[0xA0:0x100] + data[0x110:-2]


def built(plain: bytes) -> str:
    """When the image was compiled, as it says itself."""
    found = re.search(rb"([A-Z][a-z]{2} [ \d]\d \d{4})\0+(\d\d:\d\d:\d\d)\0", plain)
    return f", built {found[1].decode()} at {found[2].decode()} UTC" if found else ""


def load(path: Path, raw: bool) -> Program:
    data = path.read_bytes()
    if not data:
        raise FlashError(f"{path} is empty.")
    kind = code_key.kind(data)
    if kind:
        plain = data if kind == "plain" else code_key.decrypt(data)
        if not raw and (errors := check(plain)):
            raise FlashError("This image is damaged, or not for this radio:\n   - " + "\n   - ".join(errors))
        if not raw and b"F4HWN" in plain and LAYOUT_MARK not in plain:
            raise FlashError("This build of Fusion has another flash layout than this version of the project: it would take\n"
                             "   the slots, the configs and the apps of the radio for something else.\n"
                             "   Compile it again with ./compile-firmware.sh. With a 6.x bootloader, --raw sends it all the same.")
        return Program(data, kind, f"TK11 program, {kind}{built(plain)}")
    if raw:
        return Program(data, None, "unknown file, sent as it is (--raw)")
    if program := official(data):
        if kind := code_key.kind(program):
            return Program(program, kind, "official firmware of Quansheng", official=True)
    raise FlashError(f"{path.name} is neither an image for the TK11 nor an official file for it.\n"
                     "   The files of the UV-K1 and of the UV-K10 Pro have the same names: is it the right folder?")


def suited(program: Program, major: int, raw: bool) -> bytes:
    """The program in the form this bootloader needs."""
    if program.kind is None:
        return program.data
    wanted = WANTED.get(major)
    if wanted is None:
        raise FlashError("Unknown bootloader: only 4.x to 8.x are known to run this program.")
    if program.kind == wanted:
        say(f"🔐 This bootloader needs a program that is {wanted}: it already is")
        return program.data
    if program.official or raw:
        raise FlashError(f"This file is {program.kind}, and a {major}.x bootloader needs it {wanted}: the radio "
                         "would show a black screen." + ("\n   Leave out --raw: the image is then converted." if raw else ""))
    say(f"🔐 This bootloader needs a program that is {wanted}: converted")
    if wanted == "plain":
        return code_key.decrypt(program.data)
    return code_key.encrypt(program.data + b"\xff" * (-len(program.data) % BLOCK))


# ---------------------------------------------
# The radio
# ---------------------------------------------
def find_port() -> str:
    ports = sorted(port.device for port in list_ports.comports() if port.vid is not None)
    if len(ports) == 1:
        return ports[0]
    if ports:
        raise FlashError("Several serial ports: choose one with -p\n   - " + "\n   - ".join(ports))
    raise FlashError("No serial port found. Is the cable plugged into the computer?")


class Bootloader:
    def __init__(self, port):
        self.port, self.waiting, self.version = port, bytearray(), b""
        self.older = None       # the protocol, once it is known

    def send(self, kind: int, data: bytes = b"") -> None:
        message = struct.pack("<HH", kind, len(data)) + data
        self.port.write(b"\xab\xcd" + struct.pack("<H", len(message)) +
                        xor(message + struct.pack("<H", crc16(message))) + b"\xdc\xba")

    def receive(self, kind: int, size: int, seconds: float) -> bytes | None:
        """The next message of this type. A 5.x bootloader also keeps announcing itself."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.waiting += self.port.read(self.port.in_waiting or 1)
            for message, _ in frames(self.waiting):
                if len(message) >= size and struct.unpack_from("<H", message)[0] == kind:
                    return message
        return None

    def wait(self, seconds: float) -> str:
        message = self.receive(READY, 36, seconds)
        if message is None:
            raise FlashError("No bootloader heard. Hold PTT while switching the radio on, and push the plug fully in.")
        self.version = message[20:36]
        self.name = self.version.split(b"\0")[0].decode("ascii", "replace")
        return self.name

    def connect_older(self) -> bool:
        """What the answer holds is not known: having one is enough."""
        self.send(CONNECT, OLDER_MARK + self.version)
        return self.receive(CONNECTED, 4, 1) is not None

    def connect(self) -> None:
        """Agrees on a key, if this bootloader wants one. Does not change anything in the radio."""
        if self.older:
            self.connect_older()
            return
        unsure, answers = self.older is None and self.name.startswith("4."), 0
        for _ in range(3 if unsure else 5):
            self.mark, key = random.randbytes(4), random.randrange(len(KEYS))
            self.send(CONNECT, self.mark + self.version + bytes([key, 0, 0, 0]))
            answer = self.receive(CONNECTED, 56, 2)
            # If an earlier request is answered late too, only the last code counts
            while answer and (later := self.receive(CONNECTED, 56, 0.3)):
                answer = later
            if answer:
                start = bytes(a ^ b for a, b in zip(KEYS[key][16:], answer[24:40]))
                self.cipher = AES.new(KEYS[key][:16], AES.MODE_CBC, start)
                self.older = False
                return
            # Twice, and never in the usual way: an answer that comes late is not enough
            if unsure and self.connect_older():
                answers += 1
                if answers == 2:
                    self.older = True
                    return
        if unsure and self.name == OLDER_KNOWN:
            self.older = True
            return
        raise FlashError("The bootloader does not answer. Nothing was sent: the radio still has its program.")

    def write(self, data: bytes, progress: Progress) -> None:
        total, number = len(data) // BLOCK, random.randrange(1, 1 << 32)
        for index in range(total):
            progress.show(index)
            block = data[index * BLOCK:(index + 1) * BLOCK]
            if self.older:
                self.send(DATA, struct.pack("<IHHHxx", number, index, total, BLOCK) + block)
            else:
                self.send(DATA, struct.pack("<IHHHBB", number, index, total, BLOCK, self.version[0], 0) + self.mark +
                          self.cipher.encrypt(block))
            answer = self.receive(WRITTEN, 12, 3 if index else ERASING)
            if answer is None or answer[10] or struct.unpack_from("<IH", answer, 4) != (number, index):
                raise Interrupted(f"block {index + 1} of {total}: {'refused' if answer else 'no answer'}")
        progress.show(total)


def flash(port_name: str, program: Program, wait: float, raw: bool) -> None:
    with serial.Serial(port_name, BAUD, timeout=0.05, write_timeout=10) as port:
        boot = Bootloader(port)
        say("📻 Switch the radio off, then on again while holding PTT")
        say(f"⏳ Waiting for the bootloader ({wait:.0f} s at most)...")
        version = boot.wait(wait)
        say(f"👋 Bootloader {version} is there")

        data = suited(program, int(version[0]) if version[:1].isdigit() else -1, raw)
        data += b"\xff" * (-len(data) % BLOCK)
        total = len(data) // BLOCK
        started = time.monotonic()
        for attempt in range(1, TRIES + 1):
            boot.connect()
            say("🤝 Connected, with the older protocol" if boot.older else "🤝 Connected, with a new key")
            say(f"✍️  Writing {total} blocks of {BLOCK} bytes. Do not touch the cable or the radio")
            progress = Progress(total)
            try:
                boot.write(data, progress)
                break
            except Interrupted as problem:
                progress.stop()
                say(f"⚠️  {problem}")
                if attempt == TRIES:
                    raise FlashError("The program is not complete, and the radio will not start on it. Its bootloader is "
                                     "intact:\n   push the plug fully in, and start again.") from None
                say(f"🔁 Starting again from the first block ({attempt + 1}/{TRIES})")
        progress.stop()
        spent = time.monotonic() - started
        say("🔄 Restarting the radio")
        if not boot.older:      # with the older protocol, it restarts by itself
            boot.send(RESTART)
        port.flush()
        time.sleep(1)

    row = "%-10s | %11s | %6s | %5s | %7s | %11s"
    say()
    say("📊 Summary")
    say(row % ("Bootloader", "Written (B)", "Blocks", "Tries", "Time", "Speed"))
    say("-+-".join("-" * width for width in (10, 11, 6, 5, 7, 11)))
    say(row % (version, len(data), total, attempt, f"{int(spent) // 60}:{int(spent) % 60:02d}", f"{len(data) / 1024 / spent:.1f} KiB/s"))
    say()
    say("🎉 Flashed successfully! If the screen stays black, switch the radio off and on.")


def main() -> int:
    parser = argparse.ArgumentParser(description="Writes a program into a Quansheng TK11, through its bootloader.")
    parser.add_argument("-p", "--port", help="serial port of the cable (default: the only one there is)")
    parser.add_argument("-f", "--firmware", type=Path, default=ROOT / "build/Fusion/f4hwn.fusion.bin",
                        help="image to write (default: the Fusion preset)")
    parser.add_argument("--wait", type=float, default=60, help="seconds to wait for the radio (default: 60)")
    parser.add_argument("--raw", action="store_true", help="send a file this tool does not know, as it is")
    args = parser.parse_args()

    say()
    say("=== 🚀 Flashing a TK11 ===")
    say("---------------------------------------------")
    try:
        program = load(args.firmware, args.raw)
        size = len(program.data)
        say(f"📦 {os.path.relpath(args.firmware)}")
        say(f"   {program.title}")
        say(f"   {size} B / {size / 1024:.2f} KiB")
        port = args.port or find_port()
        say(f"🔌 {port}, {BAUD} bauds")
        flash(port, program, args.wait, args.raw)
        return 0
    except (FlashError, OSError) as error:
        say(f"❌ {error}")
    except KeyboardInterrupt:
        say("\n🛑 Stopped. If the writing had begun, flash the radio again: its bootloader is intact.")
    return 1


if __name__ == "__main__":
    sys.exit(main())
