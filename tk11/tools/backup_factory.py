#!/usr/bin/env python3
"""Saves the data of the original TK11 firmware (settings, band plan, factory
calibration: flash 0x090000 to 0x0A0FFF) to a file. Its channels are elsewhere, at
0x080000: dump_flash.py copies everything.

The radio must run this port of Fusion, switched on normally: not in bootloader
mode. Nothing is written to the radio.

    tk11/flash/.venv/bin/python tk11/tools/backup_factory.py -p /dev/cu.usbserial-XXXX
"""

import argparse
import os
import random
import struct
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial is missing: see README.md, Flash")

FIRST = 0x090000
END = 0x0A1000
BLOCK = 128
ATTEMPTS = 10
TIMEOUT = 0.3               # an answer takes about 50 ms
WRONG_SESSION = 8

HF_IF_ADDRESS = 0x0A0340    # the one factory value whose meaning is known

KEY = bytes.fromhex("166c14e62e910d402135d5401303e980")

# Where the copies go, out of what is published: see tk11/archive/README.md
DUMPS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "archive", "dumps")


class RadioError(Exception):
    pass


def new_copy(name: str) -> str:
    """Path of a new copy; the name takes the date and time."""
    return os.path.relpath(os.path.join(DUMPS, time.strftime(name)))


def save_copy(path: str, data: bytes) -> None:
    """Never in place of another file."""
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "xb") as file:
        file.write(data)


def xor(data: bytes) -> bytes:
    return bytes(b ^ KEY[i % 16] for i, b in enumerate(data))


def crc16(data: bytes) -> int:
    crc = 0
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = (crc << 1 ^ 0x1021 if crc & 0x8000 else crc << 1) & 0xFFFF
    return crc


class Radio:
    def __init__(self, port):
        self.port = port
        self.session = random.randint(1, 0xFFFFFFFF)
        self.buffer = b""

    def send(self, command: int, data: bytes) -> None:
        body = struct.pack("<HH", command, len(data)) + data
        self.port.write(b"\xab\xcd" + struct.pack("<H", len(body)) +
                        xor(body + struct.pack("<H", crc16(body))) + b"\xdc\xba")

    def next_frame(self) -> bytes | None:
        """Takes one well-formed frame out of the buffer, skipping any noise."""
        while (start := self.buffer.find(b"\xab\xcd")) >= 0:
            self.buffer = self.buffer[start:]
            if len(self.buffer) < 4:
                return None
            size = struct.unpack_from("<H", self.buffer, 2)[0]
            if 4 <= size <= 300:
                if len(self.buffer) < size + 8:
                    return None
                # Replies carry 0xFFFF where commands have their CRC
                body = xor(self.buffer[4:size + 6])
                if self.buffer[size + 6:size + 8] == b"\xdc\xba" and body[size:] == b"\xff\xff":
                    self.buffer = self.buffer[size + 8:]
                    return body[:size]
            self.buffer = self.buffer[2:]
        self.buffer = self.buffer[-1:]
        return None

    def receive(self, reply: int, timeout: float):
        """Yields the data of the frames of that type until the timeout."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            while (body := self.next_frame()) is not None:
                kind, size = struct.unpack_from("<HH", body)
                if kind == reply and size == len(body) - 4:
                    yield body[4:]
            self.buffer += self.port.read(self.port.in_waiting or 1)

    def connect(self) -> str:
        for _ in range(ATTEMPTS):
            self.send(0x0514, struct.pack("<I", self.session))
            for data in self.receive(0x0515, TIMEOUT):
                return data[:16].split(b"\0")[0].decode("ascii", "replace")
        raise RadioError("no answer. Is the radio on, in normal mode, and the cable fully plugged in?")

    def request(self, address: int, size: int):
        """Returns the status and the data of one answer, or None without any."""
        self.send(0x0738, struct.pack("<IHI", address, size, self.session))
        for data in self.receive(0x0739, TIMEOUT):
            if len(data) < 7:
                continue
            echo, count, status = struct.unpack_from("<IHB", data)
            # Another address: late answer to an earlier request
            if echo == address and len(data) == 7 + count and count == (0 if status else size):
                return status, data[7:]
        return None

    def read(self, address: int, size: int) -> bytes:
        """Replies have no checksum: only trust two identical ones in a row."""
        previous = None
        for _ in range(ATTEMPTS):
            answer = self.request(address, size)
            if answer is None:
                continue
            if answer != previous:
                previous = answer
                continue
            status, data = answer
            if status == 0:
                return data
            if status != WRONG_SESSION:
                raise RadioError(f"the radio cannot read {address:#08x} (status {status})")
            self.connect()  # it was switched off and on: open the session again
            previous = None
        if previous is None and address == FIRST:
            raise RadioError("the radio does not know this command: flash the current build first")
        raise RadioError(f"cannot read {address:#08x} reliably: check the cable")


def backup(port, path: str) -> bytes:
    radio = Radio(port)
    print(f"Radio: {radio.connect()}")

    data = b""
    while FIRST + len(data) < END:
        data += radio.read(FIRST + len(data), min(BLOCK, END - FIRST - len(data)))
        print(f"\rReading: {len(data) * 100 // (END - FIRST)} %", end="", flush=True)
    print()

    save_copy(path, data)       # only a complete one gets a file
    return data


def main() -> int:
    parser = argparse.ArgumentParser(description="Saves the factory data of a TK11, without writing to it.")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("-o", "--output", default=new_copy("tk11-factory-%Y%m%d-%H%M%S.bin"),
                        help="file to create (default: %(default)s)")
    args = parser.parse_args()

    if os.path.exists(args.output):
        print(f"backup_factory: {args.output} already exists", file=sys.stderr)
        return 1

    try:
        with serial.Serial(args.port, 38400, timeout=0.05) as port:
            data = backup(port, args.output)
    except KeyboardInterrupt:
        print("\nbackup_factory: interrupted, nothing saved", file=sys.stderr)
        return 1
    except (RadioError, OSError) as error:
        print(f"\nbackup_factory: {error}", file=sys.stderr)
        return 1

    print(f"Saved: {args.output} ({len(data)} bytes, {FIRST:#08x} to {END - 1:#08x})")

    if data.count(data[0]) == len(data):
        print(f"Warning: every byte is {data[0]:#04x}, there is no factory data in there.")
    else:
        value = struct.unpack_from("<I", data, HF_IF_ADDRESS - FIRST)[0]
        verdict = "plausible" if 1800000 <= value <= 10000000 else "NOT plausible"
        print(f"HF intermediate frequency: {value / 100000:.5f} MHz, {verdict} (21.4 MHz expected)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
