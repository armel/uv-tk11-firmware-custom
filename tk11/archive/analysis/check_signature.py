#!/usr/bin/env python3
"""Tells whether the official firmware 5.00.19 accepts a TK11. Nothing is sent to the radio.

That firmware checks a signature when it starts, then again later: the first 104 bytes at
0x1FF000, made for the number of the chip. When the two do not go together, it stops
answering the keys.

This tool does the same calculation on the computer. It only listens to the bootloader, which
announces the number of the chip on its own when the radio is switched on with PTT held. The
signature comes from the full dumps, and the secret of the calculation from the official file:
both are private, and none of them is written here. The number of the chip is not shown.

    tk11/flash/.venv/bin/python tk11/archive/analysis/check_signature.py

Try it first on a radio where 5.00.19 already ran: it must be accepted, otherwise the
calculation is wrong and the answer for another radio means nothing.
"""

import argparse
import os
import struct
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tk11/flash"), str(ROOT / "tk11/tools")]
sys.dont_write_bytecode = True
from flash import AES, BAUD, READY, FlashError, code_key, find_port, frames, official, say, serial

FIRMWARE = ROOT / "tk11/archive/firmware/tk11_v5.00.19_eng.bin"
DUMPS = "tk11/archive/dumps/tk11*-flash-*.bin"
FLASH_SIZE = 0x200000
SIGNATURE, SIGNATURE_SIZE = 0x1FF000, 104
SECRET_POINTER, SECRET = 0x118FC, 0x492A8       # in 5.00.19: where it reads the address of its 16 secret bytes
CHIP_SIZE = 6
ENOUGH = 3                                      # identical announcements: those of a 5.x have no checksum


def secret(path: Path) -> bytes:
    """The 16 secret bytes of the official firmware 5.00.19."""
    program = official(path.read_bytes())
    if program and code_key.kind(program) == "encrypted":
        program = code_key.decrypt(program[:len(program) & ~3])
        at = SECRET_POINTER - code_key.BASE
        if program[at:at + 4] == struct.pack("<I", SECRET):
            return program[SECRET - code_key.BASE:][:16]
    raise FlashError(f"{path.name} is not the official firmware 5.00.19.")


def signature(path: Path) -> bytes:
    if path.stat().st_size != FLASH_SIZE:
        raise FlashError(f"{path.name} is not a full dump of 2 MB.")
    with path.open("rb") as file:
        file.seek(SIGNATURE)
        return file.read(SIGNATURE_SIZE)


def accepted(key: bytes, chip: bytes, signed: bytes) -> bool:
    """The check of 5.00.19, at 0x1174E: AES-128 in CBC mode, over 32-bit words read backwards."""
    def words(data: bytes) -> list:
        return [data[at:at + 4][::-1] for at in range(0, len(data), 4)]

    # The first 20 words of the signature are pairs: one that is encrypted, one to find at the end
    signed, chip, key = words(signed), words(chip.ljust(16, b"\0")), words(key)
    message, expected = signed[0:20:2] + signed[20:], signed[1:20:2]
    blocks = b"".join(b"".join(message[4 * i:4 * i + 4]) + chip[i] for i in range(4))
    cipher = AES.new(b"".join((*key[:2], chip[0], chip[2])), AES.MODE_CBC, b"".join((*key[2:], chip[1], chip[3])))
    found = cipher.encrypt(blocks)
    found = [found[at:at + 4] for at in range(0, len(found), 4)]
    return all(bytes(a ^ b for a, b in zip(found[i], found[19 - i])) == expected[i] for i in range(10))


def listen(port_name: str, seconds: float) -> tuple:
    """The version of the bootloader and the number of the chip, announced several times in a row."""
    waiting, last, count = bytearray(), None, 0
    with serial.Serial(port_name, BAUD, timeout=0.05) as port:
        say("📻 Switch the radio off, then on again while holding PTT")
        say(f"👂 Listening to the bootloader ({seconds:.0f} s at most), without sending anything...")
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            waiting += port.read(port.in_waiting or 1)
            for message, _ in frames(waiting):
                if len(message) < 36 or struct.unpack_from("<H", message)[0] != READY:
                    continue
                count = count + 1 if message == last else 1
                last = message
                if count == ENOUGH:
                    version = message[20:36].split(b"\0")[0].decode("ascii", "replace")
                    return version, message[4:4 + CHIP_SIZE]
    raise FlashError("The bootloader was heard, but its announcements differ: push the plug fully in." if last else
                     "No bootloader heard. Hold PTT while switching the radio on, and push the plug fully in.")


def main() -> int:
    parser = argparse.ArgumentParser(description="Tells whether the official firmware 5.00.19 accepts a TK11, without sending anything.")
    parser.add_argument("-p", "--port", help="serial port of the cable (default: the only one there is)")
    parser.add_argument("--firmware", type=Path, default=FIRMWARE, help="official file of 5.00.19 (default: the one of the archive)")
    parser.add_argument("--dump", type=Path, action="append", help="full dump of the radio (default: all those of the archive)")
    parser.add_argument("--wait", type=float, default=60, help="seconds to wait for the radio (default: 60)")
    args = parser.parse_args()

    say()
    say("=== 🔏 Signature of a TK11 ===")
    say("---------------------------------------------")
    try:
        key = secret(args.firmware)
        say(f"📦 {os.path.relpath(args.firmware)}: official firmware 5.00.19")
        dumps = args.dump or sorted(ROOT.glob(DUMPS))
        if not dumps:
            raise FlashError(f"No full dump in {DUMPS}: make one with tk11/tools/dump_flash.py")
        signatures = {path: signature(path) for path in dumps}
        port = args.port or find_port()
        say(f"🔌 {port}, {BAUD} bauds")
        version, chip = listen(port, args.wait)
        say(f"👋 Bootloader {version} is there, with the number of its chip")
        say()
        say("🔍 The signature of each dump, with this chip:")
        found = False
        for path, signed in signatures.items():
            good = accepted(key, chip, signed)
            found |= good
            say(f"   {'✅ accepted' if good else '➖ refused '}  {path.name}")
        say()
        if found:
            say("🎉 ACCEPTED: 5.00.19 recognizes the signature of this radio.")
            return 0
        say("⛔ REFUSED: none of these dumps goes with this radio.")
        say("   On a radio where 5.00.19 already ran, the calculation is wrong: do not trust it for the other one.")
        say("   Otherwise, 5.00.19 would stop answering on this radio, if one of these dumps is its own.")
    except (FlashError, OSError) as error:
        say(f"❌ {error}")
    except KeyboardInterrupt:
        say("\n🛑 Stopped. Nothing was sent to the radio.")
    return 1


if __name__ == "__main__":
    sys.exit(main())
