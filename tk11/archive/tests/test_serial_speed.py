#!/usr/bin/env python3
"""Tries tk11/tools/serial_speed.py against fake radios whose oscillator is right, slow, fast, or
which never answer. The radio only understands the computer within 3 % of its own speed. Checks
too that the tool sends nothing but the identification request and reads of the flash memory.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_serial_speed.py
"""

import contextlib
import io
import random
import struct
import sys

sys.dont_write_bytecode = True
from common import ROOT

sys.path.insert(0, str(ROOT / "tk11/tools"))
import serial_speed
from backup_factory import crc16, xor

NAME = b"F4HWN v8.0.0"


class FakePort:
    """A radio at `speed` bauds (None: it never answers), seen through a serial port."""

    def __init__(self, speed, tolerance=0.03):
        self.speed, self.tolerance = speed, tolerance
        self.baudrate, self.waiting, self.commands = 38400, b"", set()

    @property
    def in_waiting(self):
        return len(self.waiting)

    def reset_input_buffer(self):
        self.waiting = b""

    def read(self, size):
        data, self.waiting = self.waiting[:size], self.waiting[size:]
        return data

    def write(self, frame):
        size = struct.unpack_from("<H", frame, 2)[0]
        body = xor(frame[4:size + 6])
        assert frame[:2] == b"\xab\xcd" and frame[size + 6:] == b"\xdc\xba"
        assert struct.unpack_from("<H", body, size)[0] == crc16(body[:size])
        self.commands.add(struct.unpack_from("<H", body)[0])
        if self.speed is None:
            return
        if abs(self.baudrate / self.speed - 1) > self.tolerance:
            self.waiting += b"\xab\xcd\x00\x91\x7f"     # what a wrong speed looks like
            return
        reply = struct.pack("<HH", 0x0515, 36) + NAME.ljust(36, b"\0")
        self.waiting += b"\xab\xcd" + struct.pack("<H", len(reply)) + xor(reply + b"\xff\xff") + b"\xdc\xba"


def check(title, error, at_nominal):
    port = FakePort(None if error is None else 38400 * (1 + error / 100))
    with contextlib.redirect_stdout(io.StringIO()):
        results, name = serial_speed.measure(port, tries=2)
    centre = serial_speed.middle(results, 2)
    assert port.commands == {0x0514}, port.commands
    if error is None:
        assert centre is None and name is None
    else:
        assert name == NAME.decode() and abs(centre - error) <= 0.5, (centre, error)
        assert (results[0] == 2) == at_nominal
    print(f"ok: {title}")


class TimedPort(FakePort):
    """The same, whose bytes arrive one after the other, handed over by the cable every `step`
    seconds. It loses a part of the requests. Its clock only moves when the port is read."""

    def __init__(self, error, step, lost):
        super().__init__(38400)
        self.byte = 10 / (38400 * (1 + error / 100))
        self.step, self.lost = step, lost
        self.now, self.start, self.line = 0.0, 0.0, b""
        self.random = random.Random(11)

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds

    def reset_input_buffer(self):
        self.waiting = self.line = b""

    def write(self, frame):
        size = struct.unpack_from("<H", frame, 2)[0]
        body = xor(frame[4:size + 6])
        if struct.unpack_from("<H", body)[0] != 0x0738:
            return super().write(frame)
        self.commands.add(0x0738)
        address, count, _ = struct.unpack_from("<IHI", body, 4)
        if self.random.random() < self.lost:
            return None
        reply = struct.pack("<HHIHB", 0x0739, 7 + count, address, count, 0) + bytes(count)
        self.line = b"\xab\xcd" + struct.pack("<H", len(reply)) + xor(reply + b"\xff\xff") + b"\xdc\xba"
        self.start = self.now + self.random.uniform(0.005, 0.02)
        return None

    def read(self, size):
        if self.waiting:
            return super().read(size)
        self.now = (self.now // self.step + 1) * self.step + self.random.uniform(0, 0.0002)
        arrived = max(0, int((self.now - self.start) / self.byte))
        data, self.line = self.line[:arrived], self.line[arrived:]
        self.start += len(data) * self.byte
        return data


def check_timing(title, error, step, lost, expected):
    port = TimedPort(error, step, lost)
    clock, serial_speed.time = serial_speed.time, port
    timeout, serial_speed.TIMEOUT = serial_speed.TIMEOUT, 0.2
    try:
        speeds = serial_speed.real_speed(port)
    finally:
        serial_speed.time, serial_speed.TIMEOUT = clock, timeout
    found = (sum(speeds) / len(speeds) / 38400 - 1) * 100
    assert abs(found - error) < 0.7, (title, found)
    assert expected in serial_speed.verdict(speeds), serial_speed.verdict(speeds)
    assert port.commands == {0x0514, 0x0738}, port.commands
    print(f"ok: {title} (found {found:+.1f} %)")


def main() -> int:
    serial_speed.TIMEOUT = 0.01
    check("right oscillator", 0, True)
    check("2 % slow, still understood", -2, True)
    check("6 % slow, lost at 38400 bauds", -6, False)
    check("7 % fast, lost at 38400 bauds", 7, False)
    check("no answer at all", None, False)

    check_timing("timed: right oscillator", 0, 0.001, 0, "speed is right")
    check_timing("timed: 4 % slow, most requests lost", -4, 0.001, 0.8, "wrong enough")
    check_timing("timed: 5 % fast, cable that hands over every 8 ms", 5, 0.008, 0.3, "wrong enough")
    check_timing("timed: 2.5 % slow", -2.5, 0.001, 0, "compare with")
    assert "unknown" in serial_speed.verdict([])

    port = FakePort(None)
    port.reset_input_buffer = lambda: None
    port.waiting = b"\0\xffUV-K5 Firmware, EGZUMER+F4HWN v8.0.0\r\n"
    heard = serial_speed.listen(port, 1)
    assert "EGZUMER+F4HWN v8.0.0\nFusion sends" in serial_speed.explain(heard) and not port.commands
    assert "not the name" in serial_speed.explain(b"\x12\x34") and "no result" in serial_speed.explain(b"")
    assert serial_speed.listen(FakePort(None), 0.05) == b""
    print("ok: what the radio sends when it starts")
    return 0


if __name__ == "__main__":
    sys.exit(main())
