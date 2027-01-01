#!/usr/bin/env python3
"""Tries tk11/tools/boot_version.py and tk11/tools/boot_connect.py on a fake bootloader. The first must
never send anything, the second nothing else than connection requests.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_boot_version.py
"""

import os
import pty
import select
import struct
import subprocess
import sys
import time
import tty
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tk11/tools"))
from backup_factory import crc16, xor
from boot_version import frames


def frame(message: bytes, checksum: bool = True) -> bytes:
    body = xor(message + struct.pack("<H", crc16(message)))
    if not checksum:        # what a real 5.00.01 sends
        body = body[:-2] + b"\xff\xff"
    return b"\xab\xcd" + struct.pack("<H", len(message)) + body + b"\xdc\xba"


def ready(version: bytes) -> bytes:
    return struct.pack("<HH", 504, 32) + bytes(range(16)) + version.ljust(16, b"\0")


def listen(chunks: list) -> tuple:
    radio, port = pty.openpty()
    tty.setraw(port)
    tool = subprocess.Popen([sys.executable, "-B", ROOT / "tk11/tools/boot_version.py", "-p", os.ttyname(port), "--wait", "2"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    tool.stdout.readline()
    for chunk in chunks:
        time.sleep(0.02)
        os.write(radio, chunk)
    output = tool.stdout.read()
    silent = not select.select([radio], [], [], 0)[0]
    return tool.wait(), output, silent


def connect(answers_from: int, beacon: bytes, size: int) -> tuple:
    """The fake answers from this request on; returns the code, the output and what it received."""
    radio, port = pty.openpty()
    tty.setraw(port)
    tool = subprocess.Popen([sys.executable, "-B", ROOT / "tk11/tools/boot_connect.py", "-p", os.ttyname(port), "--wait", "3"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    waiting, received = bytearray(), []
    while tool.poll() is None:
        if len(received) < answers_from:
            os.write(radio, beacon)
        if select.select([radio], [], [], 0.2)[0]:
            waiting += os.read(radio, 1024)
        for message, crc in frames(waiting):
            received.append((struct.unpack_from("<HH", message), message[8:24].rstrip(b"\0"), crc == crc16(message)))
            if len(received) == answers_from:
                os.write(radio, beacon + frame(struct.pack("<HH", 530, size) + bytes(size)))
    return tool.returncode, tool.stdout.read(), received


V5, V6 = frame(ready(b"5.00.01"), False), frame(ready(b"6.00.01"))
RAW4 = b"4.00.03\0\x02\xff\xa5\x01\xff\x01\xff\x01"       # what follows the version is not zero
V4 = frame(ready(RAW4), False)
USUAL, OLDER = ((528, 24), b"4.00.03", True), ((528, 20), RAW4, True)
CASES = {
    "5.x, in pieces after noise": ([b"\0junk\xab", V5[:9], V5[9:], V5, V5], 0, "checksum: none"),
    "6.x, with a checksum": ([V6] * 3, 0, "checksum: good"),
    "one damaged message": ([V5[:20] + V5[21:], V5, V5, V5], 0, "Bootloader: 5.00.01 "),
    "another message": ([frame(struct.pack("<HH", 530, 0))], 1, "message 530, 4 bytes"),
    "something else": ([b"hello\r\n"], 1, "68 65 6c 6c 6f"),
    "nothing": ([], 1, "Nothing received"),
}

usual = ((528, 24), b"5.00.01", True)
CONNECTIONS = {
    "connection at once": (V5, 52, 0, [usual], "Request 1: ANSWERED"),
    "connection at the third request": (V5, 52, 0, [usual] * 3, "Request 3: ANSWERED"),
    "no connection": (V5, 52, 1, [usual] * 8, "never answered"),
    "4.x, usual protocol": (V4, 52, 0, [USUAL], "Request 1: ANSWERED"),
    "4.x, older protocol": (V4, 8, 0, [USUAL, OLDER], "Request 2 (older protocol): ANSWERED, 12 bytes"),
    "4.x, no connection": (V4, 8, 1, [USUAL, OLDER] * 4, "never answered"),
}


def check(name: str) -> bool:
    if name in CASES:
        chunks, code, words = CASES[name]
        got, output, good = listen(chunks)          # good: it sent nothing
        received = None
    else:
        beacon, size, code, expected, words = CONNECTIONS[name]
        got, output, received = connect(99 if code else len(expected), beacon, size)
        good = received == expected
    good = good and got == code and words in output
    print("ok  " if good else "FAIL", name, "" if good else f"\n{got} {received}\n{output}")
    return good


if __name__ == "__main__":
    names = [*CASES, *CONNECTIONS]
    with ThreadPoolExecutor() as pool:
        failed = list(pool.map(check, names)).count(False)
    print(f"{failed} FAILED" if failed else "ALL GOOD", f"({len(names)} tests)")
    sys.exit(bool(failed))
