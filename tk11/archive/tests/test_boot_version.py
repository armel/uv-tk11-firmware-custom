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


def connect(answers_from: int) -> tuple:
    """The fake answers from this request on; returns the code, the output and what it received."""
    radio, port = pty.openpty()
    tty.setraw(port)
    tool = subprocess.Popen([sys.executable, "-B", ROOT / "tk11/tools/boot_connect.py", "-p", os.ttyname(port), "--wait", "3"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    waiting, received = bytearray(), []
    while tool.poll() is None:
        if len(received) < answers_from:
            os.write(radio, V5)
        if select.select([radio], [], [], 0.2)[0]:
            waiting += os.read(radio, 1024)
        for message, crc in frames(waiting):
            received.append((struct.unpack_from("<HH", message), message[8:24].rstrip(b"\0"), crc == crc16(message)))
            if len(received) == answers_from:
                os.write(radio, V5 + frame(struct.pack("<HH", 530, 52) + bytes(52)))
    return tool.returncode, tool.stdout.read(), received


V5, V6 = frame(ready(b"5.00.01"), False), frame(ready(b"6.00.01"))
CASES = {
    "5.x, in pieces after noise": ([b"\0junk\xab", V5[:9], V5[9:], V5, V5], 0, "checksum: none"),
    "6.x, with a checksum": ([V6] * 3, 0, "checksum: good"),
    "one damaged message": ([V5[:20] + V5[21:], V5, V5, V5], 0, "Bootloader: 5.00.01 "),
    "another message": ([frame(struct.pack("<HH", 530, 0))], 1, "message 530, 4 bytes"),
    "something else": ([b"hello\r\n"], 1, "68 65 6c 6c 6f"),
    "nothing": ([], 1, "Nothing received"),
}

if __name__ == "__main__":
    failed = 0
    for name, (chunks, code, words) in CASES.items():
        got, output, silent = listen(chunks)
        good = got == code and words in output and silent
        failed += not good
        print("ok  " if good else "FAIL", name, "" if good else f"\n{got} {silent}\n{output}")
    for name, first, code, count, words in (("connection at once", 1, 0, 1, "Request 1: ANSWERED"),
                                            ("connection at the third request", 3, 0, 3, "Request 3: ANSWERED"),
                                            ("no connection", 99, 1, 8, "never answered")):
        got, output, received = connect(first)
        good = got == code and words in output and received == [((528, 24), b"5.00.01", True)] * count
        failed += not good
        print("ok  " if good else "FAIL", name, "" if good else f"\n{got} {received}\n{output}")
    print(f"{failed} FAILED" if failed else "ALL GOOD", f"({len(CASES) + 3} tests)")
    sys.exit(bool(failed))
