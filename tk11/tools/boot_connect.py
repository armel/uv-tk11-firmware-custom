#!/usr/bin/env python3
"""Asks the bootloader of a TK11 for a connection, as an update does, and stops there.

It shows whether the bootloader hears the computer. No part of a firmware is ever sent.
Run it, then switch the radio on with PTT held; switch it off afterwards.

    tk11/flash/.venv/bin/python tk11/tools/boot_connect.py -p /dev/cu.usbserial-XXXX
"""

import argparse
import random
import struct
import sys
import time

from backup_factory import crc16, serial, xor
from boot_version import READY, frames

REQUEST, ANSWER = 528, 530
REQUESTS = 8


def request(version: bytes) -> bytes:
    message = struct.pack("<HHI16sBxxx", REQUEST, 24, random.randint(1, 0x7FFFFFFF), version, random.randint(0, 15))
    body = xor(message + struct.pack("<H", crc16(message)))
    return b"\xab\xcd" + struct.pack("<H", len(message)) + body + b"\xdc\xba"


def listen(port, waiting: bytearray, seconds: float, wanted: int, heard: dict):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        waiting += port.read(256)
        for message, _ in frames(waiting):
            kind = struct.unpack_from("<H", message)[0] if len(message) >= 2 else None
            heard[kind] = heard.get(kind, 0) + 1
            if kind == wanted and len(message) >= 20:
                return message
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Asks the bootloader for a connection, without sending any firmware.")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("--wait", type=float, default=60, help="seconds to wait for the radio (default: 60)")
    args = parser.parse_args()

    waiting, heard = bytearray(), {}
    try:
        with serial.Serial(args.port, 38400, timeout=0.05) as port:
            print("Waiting. Switch the radio on with PTT held.", flush=True)
            ready = listen(port, waiting, args.wait, READY, heard)
            if not ready:
                print("Nothing received: check the cable and the port, and hold PTT while switching on.")
                return 1
            version = ready[20:36].split(b"\0")[0]
            print(f"Bootloader: {version.decode('ascii', 'backslashreplace')}", flush=True)
            for attempt in range(1, REQUESTS + 1):
                heard.clear()
                port.write(request(version))
                answer = listen(port, waiting, 1, ANSWER, heard)
                others = ", ".join(f"message {kind}: {count}" for kind, count in heard.items()) or "nothing"
                print(f"Request {attempt}: {'ANSWERED' if answer else 'no answer'}   (heard: {others})", flush=True)
                if answer:
                    print("The bootloader hears the computer. No firmware was sent. Switch the radio off.")
                    return 0
    except serial.SerialException as error:
        print(f"boot_connect: {error}", file=sys.stderr)
        return 1
    print("The bootloader never answered: push the plug fully in, then try again.")
    return 1


if __name__ == "__main__":
    sys.exit(main())
