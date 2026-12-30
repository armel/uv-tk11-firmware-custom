#!/usr/bin/env python3
"""Reads the version of the bootloader of a TK11, which announces it on its own.

This tool only listens: it never sends anything to the radio. Run it, then switch the
radio on with PTT held. The same message holds the serial number of the chip, which is
not shown.

    tk11/flash/.venv/bin/python tk11/tools/boot_version.py -p /dev/cu.usbserial-XXXX
"""

import argparse
import struct
import sys
import time

from backup_factory import crc16, serial, xor

READY = 504                 # type, length, chip number (16 bytes), version (16 bytes)
ENOUGH = 3                  # identical announcements


def frames(data: bytearray):
    """Takes the complete frames out of the received bytes."""
    while (start := data.find(b"\xab\xcd")) >= 0:
        del data[:start]
        if len(data) < 8:
            return
        length = struct.unpack_from("<H", data, 2)[0]
        if length > 2048:
            del data[:2]
            continue
        if len(data) < length + 8:
            return
        if data[length + 6:length + 8] != b"\xdc\xba":
            del data[:2]
            continue
        raw = bytes(data[4:length + 6])
        del data[:length + 8]
        body = xor(raw)
        crc = struct.unpack_from("<H", body, length)[0]
        # The bootloader sends 0xFFFF in place of a checksum, as is
        yield body[:length], None if raw[length:] == b"\xff\xff" else crc


def main() -> int:
    parser = argparse.ArgumentParser(description="Reads the version of the bootloader, without sending anything.")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("--wait", type=float, default=60, help="seconds to listen (default: 60)")
    args = parser.parse_args()

    waiting, received, seen, others = bytearray(), bytearray(), {}, set()
    try:
        with serial.Serial(args.port, 38400, timeout=0.1) as port:
            print("Listening. Switch the radio on with PTT held.", flush=True)
            end = time.monotonic() + args.wait
            while time.monotonic() < end and max(seen.values(), default=0) < ENOUGH:
                data = port.read(256)
                waiting += data
                received += data[:max(0, 64 - len(received))]
                for message, crc in frames(waiting):
                    kind = struct.unpack_from("<H", message)[0] if len(message) >= 2 else None
                    if kind != READY or len(message) < 36:
                        others.add(f"message {kind}, {len(message)} bytes")
                        continue
                    version = message[20:36].split(b"\0")[0].decode("ascii", "backslashreplace")
                    check = "none" if crc is None else "good" if crc == crc16(message) else "wrong"
                    key = (version, len(message), check)
                    seen[key] = seen.get(key, 0) + 1
    except serial.SerialException as error:
        print(f"boot_version: {error}", file=sys.stderr)
        return 1

    for (version, length, check), count in seen.items():
        print(f"Bootloader: {version}   (heard {count} times, {length} bytes, checksum: {check})")
    for other in sorted(others):
        print(f"Also heard: {other}")
    if seen:
        return 0
    if received:
        print(f"No announcement understood. First bytes received: {received.hex(' ')}")
    else:
        print("Nothing received: check the cable and the port, and hold PTT while switching on.")
    return 1


if __name__ == "__main__":
    sys.exit(main())
