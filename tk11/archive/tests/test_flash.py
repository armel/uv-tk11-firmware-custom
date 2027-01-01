#!/usr/bin/env python3
"""Tries tk11/flash/flash.py on a fake bootloader, which decrypts and keeps what it receives.

Its rules are those of the code of the 5.00.01 and 6.00.01 bootloaders, which only differ by
their number. A 5.00.01 announces itself without a pause, also in front of its answers.
The older protocol of a 4.00.03 follows its description in
https://github.com/armel/uv-tk11-firmware-custom/issues/1, not a code that was read: these
tests show that flash.py does what is described, not that a radio accepts it.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_flash.py
"""

import os
import pty
import random
import select
import struct
import subprocess
import sys
import tempfile
import time
import tty
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from Crypto.Cipher import AES

ROOT = Path(__file__).resolve().parents[3]
sys.dont_write_bytecode = True
sys.path[:0] = [str(ROOT / "tk11/tools"), str(ROOT / "tk11/flash")]
import code_key
from backup_factory import crc16, xor
from boot_version import frames
from common import last_dump
from flash import KEYS, official
from memory_map import LAYOUT_MARK

FLASH = Path(os.environ.get("FLASH_PY", ROOT / "tk11/flash/flash.py"))


def frame(message: bytes) -> bytes:
    body = xor(message + struct.pack("<H", crc16(message)))
    return b"\xab\xcd" + struct.pack("<H", len(message)) + body + b"\xdc\xba"


class Bootloader:
    def __init__(self, version: bytes, pause: float, always: bool, deaf: bool = False, lost: tuple = (), late: bool = False):
        self.version, self.pause, self.always, self.deaf = version, pause, always, deaf
        self.lost, self.late = set(lost), late      # blocks whose answer gets lost once; first connection answered late
        self.mark, self.cipher, self.held = None, None, b""
        self.ready_for_blocks = False
        self.erased = self.refused = self.next = 0
        self.image, self.restarted, self.heard, self.older_heard = b"", False, 0, 0

    def ready(self) -> bytes:
        return frame(struct.pack("<HH16s16s", 504, 32, bytes(16), self.version))

    def answer(self, message: bytes) -> bytes:
        kind = struct.unpack_from("<H", message)[0]
        self.heard += 1
        if kind == 1501:
            self.restarted = True
        if kind == 528 and len(message) < 28:
            self.older_heard += 1
            message += struct.pack("<H", crc16(message))    # what follows it in the memory of the radio
        if kind == 528 and message[8] in (self.version[0], ord("*")) and message[24] < 16 and not self.deaf:
            code, key = random.randbytes(16), KEYS[message[24]]
            self.mark, self.ready_for_blocks = message[4:8], True
            self.cipher = AES.new(key[:16], AES.MODE_CBC, bytes(a ^ b for a, b in zip(key[16:], code)))
            answer = frame(struct.pack("<HH16sB3x16s16x", 530, 52, self.version, self.version[0], code))
            if self.late:
                self.late, self.held = False, answer
                return b""
            answer, self.held = self.held + answer, b""
            return answer
        if kind == 505:
            number, index = struct.unpack_from("<IH", message, 4)
            if message[16:20] != self.mark or message[14] not in (self.version[0], ord("*")):
                return self.refuse()
            if not self.ready_for_blocks:
                return b""
            if index == 0:
                self.erased, self.image, self.number = self.erased + 1, b"", number
            elif index != self.next or number != self.number:
                self.ready_for_blocks = False
                return self.refuse()
            self.image += self.cipher.decrypt(message[20:276])
            self.next = index + 1
            self.ready_for_blocks = self.next != struct.unpack_from("<H", message, 10)[0]
            if index in self.lost:
                self.lost.discard(index)
                return b""
            return frame(struct.pack("<HHIHBB", 506, 8, number, index, 0, self.version[0]))
        return b""

    def refuse(self) -> bytes:
        self.refused += 1
        return frame(struct.pack("<HHIHBB", 506, 8, 0, 0, 1, self.version[0]))


class Older(Bootloader):
    """No key, shorter messages, and it restarts by itself. reply: the size of its answer to a connection."""
    def __init__(self, version: bytes, reply: int | None, **faults):
        super().__init__(version + b"\0\x02\xff\xa5\x01\xff\x01\xff\x01", 0.5, True, **faults)
        self.reply = reply

    def answer(self, message: bytes) -> bytes:
        kind = struct.unpack_from("<H", message)[0]
        self.heard += 1
        if self.restarted:
            return b""
        if kind == 528 and message[4:] == struct.pack("<I", 0x1234) + self.version:
            self.older_heard += 1
            self.ready_for_blocks = True
            return frame(struct.pack("<HH", 530, self.reply) + bytes(self.reply)) if self.reply else b""
        if kind == 505 and len(message) == 272 and self.ready_for_blocks:
            number, index, total, size, rest = struct.unpack_from("<IHHHH", message, 4)
            if index == 0:
                self.erased, self.image = self.erased + 1, b""
            elif index != self.next:
                self.ready_for_blocks = False
                return self.refuse()
            assert size == 256 and rest == 0
            self.image += message[16:]
            self.next = index + 1
            self.restarted = self.next == total
            if index in self.lost:
                self.lost.discard(index)
                return b""
            return frame(struct.pack("<HHIHBB", 506, 8, number, index, 0, 0))
        return b""


def flash(boot: Bootloader, image: bytes, raw: bool, limit: float = 50) -> tuple:
    radio, port = pty.openpty()
    tty.setraw(port)
    with tempfile.NamedTemporaryFile(suffix=".bin") as file, tempfile.TemporaryFile() as output:
        file.write(image)
        file.flush()
        tool = subprocess.Popen([sys.executable, "-B", FLASH, "-p", os.ttyname(port), "-f", file.name,
                                 *(["--raw"] if raw else [])],
                                stdout=output, stderr=subprocess.STDOUT)
        os.set_blocking(radio, False)
        waiting, sending, announced, end = bytearray(), b"", 0.0, time.monotonic() + limit
        while tool.poll() is None and time.monotonic() < end:
            if (boot.always or not boot.mark) and not sending and time.monotonic() - announced > boot.pause:
                announced = time.monotonic()
                sending = boot.ready()
            readable, writable, _ = select.select([radio], [radio] if sending else [], [], 0.003)
            if writable:
                sending = sending[os.write(radio, sending):]
            if readable:
                waiting += os.read(radio, 4096)
                for message, _ in frames(waiting):
                    sending += (boot.ready() * 3 if boot.always else b"") + boot.answer(message)
        tool.kill()
        code = tool.wait()
        output.seek(0)
        return code, output.read().decode()


def old(**faults) -> Bootloader:
    return Bootloader(b"5.00.01", 0.012, True, **faults)


def new(**faults) -> Bootloader:
    return Bootloader(b"6.00.01", 0.2, False, **faults)


ANY = random.randbytes(20 * 256 - 40)
PLAIN = (ROOT / "build/Fusion/f4hwn.fusion.bin").read_bytes()
assert PLAIN.count(LAYOUT_MARK) == 1, "compile the firmware first: this build has another flash layout"
NO_MARK, OTHER = PLAIN.replace(LAYOUT_MARK, bytes(len(LAYOUT_MARK))), PLAIN.replace(LAYOUT_MARK, LAYOUT_MARK[:-2] + b"1\0")
LATER = PLAIN.replace(LAYOUT_MARK, LAYOUT_MARK[:-1] + b"0")        # layout 20: it starts with the same text
PADDED = PLAIN + b"\xff" * (-len(PLAIN) % 256)
ENCRYPTED = code_key.encrypt(PADDED)
OFFICIAL = (ROOT / "tk11/archive/firmware/tk11_v5.00.19_eng.bin").read_bytes()
DAMAGED = PLAIN[:4] + bytes(4) + PLAIN[8:]
K1 = ROOT.parent / "uv-k1-k5v3-firmware-custom/build/Fusion/f4hwn.fusion.bin"

# Bootloader, file, with --raw, what must be in the flash memory (None: must not be erased), erased how many times
CASES = {
    "any file as it is, 6.x": (new(), ANY, True, ANY, 1),
    "any file as it is, 5.x, announcements in front of the answers": (old(), ANY, True, ANY, 1),
    "no answer to the connection": (old(deaf=True), PLAIN, False, None, 0),
    "Fusion, 6.x": (new(), PLAIN, False, PLAIN, 1),
    "Fusion, 5.x": (old(), PLAIN, False, ENCRYPTED, 1),
    "encrypted Fusion, 6.x": (new(), ENCRYPTED, False, PADDED, 1),
    "Fusion, 4.x": (Bootloader(b"4.00.01", 0.012, True), PLAIN, False, ENCRYPTED, 1),
    "Fusion, 7.x": (Bootloader(b"7.00.01", 0.2, False), PLAIN, False, PLAIN, 1),
    "Fusion, 8.x": (Bootloader(b"8.00.01", 0.2, False), PLAIN, False, PLAIN, 1),
    "encrypted Fusion, 5.x": (old(), ENCRYPTED, False, ENCRYPTED, 1),
    "Fusion as it is, 6.x": (new(), PLAIN, True, PLAIN, 1),
    "encrypted Fusion as it is, 5.x": (old(), ENCRYPTED, True, ENCRYPTED, 1),
    "official 5.00.19, 5.x": (old(), OFFICIAL, False, official(OFFICIAL), 1),
    "Fusion with another flash layout, --raw": (new(), OTHER, True, OTHER, 1),
    "one answer lost, 6.x": (new(lost=(7,)), ANY, True, ANY, 2),
    "two answers lost, 5.x": (old(lost=(3, 19)), ANY, True, ANY, 3),
    "connection answered late, 6.x": (new(late=True), ANY, True, ANY, 1),
    "connection answered late, 5.x": (old(late=True), ANY, True, ANY, 1),
    "connection answered late, 4.x": (Bootloader(b"4.00.05", 0.012, True, late=True), PLAIN, False, ENCRYPTED, 1),
    "no answer to the connection, 4.x": (Bootloader(b"4.00.05", 0.012, True, deaf=True), PLAIN, False, None, 0),
    "older protocol, 4.00.03": (Older(b"4.00.03", 8), PLAIN, False, ENCRYPTED, 1),
    "older protocol, 4.00.03, long answer": (Older(b"4.00.03", 52), PLAIN, False, ENCRYPTED, 1),
    "older protocol, 4.00.03, silent": (Older(b"4.00.03", None), PLAIN, False, ENCRYPTED, 1),
    "older protocol, 4.00.03, one answer lost": (Older(b"4.00.03", 8, lost=(7,)), PLAIN, False, ENCRYPTED, 2),
    "older protocol, another 4.x": (Older(b"4.01.02", 8), PLAIN, False, ENCRYPTED, 1),
    "older protocol, another 4.x, silent": (Older(b"4.01.02", None), PLAIN, False, None, 0),
}
# Same, but nothing at all may be sent, not even a request
REFUSED = {
    "Fusion as it is, 5.x": (old(), PLAIN, True),
    "encrypted Fusion as it is, 6.x": (new(), ENCRYPTED, True),
    "official 5.00.19, 6.x": (new(), OFFICIAL, False),
    "damaged Fusion, 6.x": (new(), DAMAGED, False),
    "damaged Fusion, 5.x": (old(), DAMAGED, False),
    "Fusion as it is, 4.00.03": (Older(b"4.00.03", 8), PLAIN, True),
    "official 5.00.19, 8.x": (Bootloader(b"8.00.01", 0.2, False), OFFICIAL, False),
    "Fusion, unknown 3.x bootloader": (Bootloader(b"3.00.01", 0.2, False), PLAIN, False),
    "Fusion, unknown 9.x bootloader": (Bootloader(b"9.00.01", 0.2, False), PLAIN, False),
    "Fusion from before the layout had a number, 6.x": (new(), NO_MARK, False),
    "Fusion with another flash layout, 6.x": (new(), OTHER, False),
    "Fusion with flash layout 20, 6.x": (new(), LATER, False),
    "Fusion with another flash layout, encrypted, 5.x": (old(), code_key.encrypt(OTHER + b"\xff" * (-len(OTHER) % 256)), False),
    "any file, without --raw": (new(), ANY, False),
    "empty file": (new(), b"", False),
}
if K1.exists():
    REFUSED["Fusion of the UV-K1"] = (new(), K1.read_bytes(), False)


def check(name: str) -> bool:
    boot, image, raw, expected, erased = CASES[name] if name in CASES else (*REFUSED[name], None, 0)
    code, output = flash(boot, image, raw)
    if expected is not None:
        expected += b"\xff" * (-len(expected) % 256)
        good = code == 0 and boot.image == expected and boot.erased == erased and boot.restarted
    else:
        good = code != 0 and not boot.erased and not boot.restarted and (name in CASES or not boot.heard)
    good = good and "Traceback" not in output and (boot.version[:1] == b"4" or not boot.older_heard)
    print("ok  " if good else "FAIL", name,
          "" if good else f"\ncode {code}, erased {boot.erased} times, {len(boot.image)} bytes kept, "
          f"exact: {boot.image == expected}, refused {boot.refused}, heard {boot.heard}\n{output[-900:]}")
    return good


def same_keys() -> bool:
    """The keys of flash.py are those of the bootloader, which was copied from a real radio."""
    good = b"".join(KEYS) == last_dump("flash").read_bytes()[0x3AF0:0x3CF0]
    print("ok  " if good else "FAIL", "keys of the bootloader")
    return good


if __name__ == "__main__":
    with ThreadPoolExecutor() as pool:
        failed = [same_keys(), *pool.map(check, [*CASES, *REFUSED])].count(False)
    print(f"{failed} FAILED" if failed else "ALL GOOD", f"({len(CASES) + len(REFUSED) + 1} tests)")
    sys.exit(bool(failed))
