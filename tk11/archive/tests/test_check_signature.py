#!/usr/bin/env python3
"""Tries tk11/archive/analysis/check_signature.py on a fake bootloader. The tool must read the
number of the chip from the announcement, judge the signature of a dump, and send nothing.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_check_signature.py

The calculation itself was checked against the real code of 5.00.19 during development; here only
the listening and the verdict are tried, with a made-up chip and a forged signature built the way
the firmware expects.
"""

import os
import pty
import select
import struct
import subprocess
import sys
import tempfile
import time
import tty
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.dont_write_bytecode = True
sys.path[:0] = [str(ROOT / "tk11/archive/analysis"), str(ROOT / "tk11/flash"), str(ROOT / "tk11/tools")]
import check_signature as cs
from backup_factory import crc16, xor

TOOL = ROOT / "tk11/archive/analysis/check_signature.py"
CHIP = bytes.fromhex("a1b2c3d4e5f6")


def frame(message: bytes) -> bytes:
    body = xor(message + struct.pack("<H", crc16(message)))[:-2] + b"\xff\xff"   # a 5.x sends no checksum
    return b"\xab\xcd" + struct.pack("<H", len(message)) + body + b"\xdc\xba"


def ready(chip: bytes, version: bytes = b"5.00.19") -> bytes:
    return struct.pack("<HH", cs.READY, 32) + chip.ljust(4, b"\0") + bytes(12) + version.ljust(16, b"\0")


def forge(secret: bytes, chip: bytes) -> bytes:
    """A signature that the check of 5.00.19 accepts for this chip, built as the inverse of its test."""
    def words(data: bytes) -> list:
        return [data[at:at + 4][::-1] for at in range(0, len(data), 4)]

    key, chip = words(secret), words(chip.ljust(16, b"\0"))
    message = [bytes([i, i, i, i]) for i in range(16)]
    blocks = b"".join(b"".join(message[4 * i:4 * i + 4]) + chip[i] for i in range(4))
    cipher = cs.AES.new(b"".join((*key[:2], chip[0], chip[2])), cs.AES.MODE_CBC, b"".join((*key[2:], chip[1], chip[3])))
    found = cipher.encrypt(blocks)
    found = [found[at:at + 4] for at in range(0, len(found), 4)]
    expected = [bytes(a ^ b for a, b in zip(found[i], found[19 - i])) for i in range(10)]
    signed = [None] * 26
    for i in range(10):
        signed[2 * i], signed[2 * i + 1] = message[i], expected[i]
    signed[20:26] = message[10:16]
    return b"".join(word[::-1] for word in signed)


def dump(signature: bytes) -> Path:
    file = tempfile.NamedTemporaryFile(prefix="fake-flash-", suffix=".bin", delete=False)
    blank = bytearray(b"\xff" * cs.FLASH_SIZE)
    blank[cs.SIGNATURE:cs.SIGNATURE + len(signature)] = signature
    file.write(blank)
    file.close()
    return Path(file.name)


def run(dump_path: Path) -> tuple:
    """Launches the tool, feeds the announcement, returns its code, its output and whether it stayed silent."""
    radio, port = pty.openpty()
    tty.setraw(port)
    tool = subprocess.Popen(
        [sys.executable, "-B", TOOL, "-p", os.ttyname(port), "--dump", dump_path, "--wait", "3"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    announcement = frame(ready(CHIP))
    end = time.monotonic() + 3
    while tool.poll() is None and time.monotonic() < end:
        os.write(radio, announcement)
        time.sleep(0.05)
    silent = not select.select([radio], [], [], 0)[0]
    return tool.wait(timeout=5), tool.stdout.read(), silent


def main() -> int:
    secret = cs.secret(cs.FIRMWARE)
    good = forge(secret, CHIP)
    assert cs.accepted(secret, CHIP, good), "the forged signature should pass"
    assert not cs.accepted(secret, CHIP, good[:-1] + bytes([good[-1] ^ 1])), "a changed signature should not pass"

    failures = []

    mine = dump(good)
    code, output, silent = run(mine)
    mine.unlink()
    if not (code == 0 and "ACCEPTED" in output):
        failures.append(f"a matching signature should be accepted (code {code}):\n{output}")
    if not silent:
        failures.append("the tool sent something to the radio")

    other = dump(good[:-1] + bytes([good[-1] ^ 0x80]))
    code, output, silent = run(other)
    other.unlink()
    if not (code == 1 and "REFUSED" in output):
        failures.append(f"a wrong signature should be refused (code {code}):\n{output}")
    if not silent:
        failures.append("the tool sent something to the radio on the refused case")

    if failures:
        for failure in failures:
            print("FAIL:", failure)
        return 1
    print("test_check_signature: the tool reads the chip, judges the signature, and sends nothing (OK)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
