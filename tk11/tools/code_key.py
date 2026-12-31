#!/usr/bin/env python3
"""The encryption of the programs of TK11 radios with a 4.x or 5.x bootloader.

The flash memory of these radios holds an encrypted program, which the AP8048 decrypts as it
reads it. Each 32-bit word depends on its address only, so the same steps, reversed, encrypt.
Method and constants: Daniel-Mor, https://github.com/fagci/tk11-fw/issues/2, found from the
official firmware 5.00.19. They are known from 0x008000 to 0x05FFFF.

flash.py encrypts by itself. To only write the encrypted image, for another flashing
tool (build/Fusion/f4hwn.fusion.boot5.bin):

    python3 tk11/tools/code_key.py build/Fusion/f4hwn.fusion.bin
"""

import struct
import sys
from pathlib import Path

sys.path.append(str(Path(__file__).resolve().parents[2] / "cmake"))
from check_image import check

BASE, END = 0x8000, 0x60000
MAGIC = struct.pack("<I", 0xB0BEBDC9)       # at 0x9C, see check_image.py

KEYS = (0x7696CB25, 0xE4A1AE04, 0x61C5FC30, 0x57ED7866)

# Key, then what is reversed or inverted: key bytes, key bits, address bytes, bytes of the word
MODES = (
    (0, 1, 0, 1, 1), (1, 0, 1, 1, 1), (2, 1, 1, 1, 0), (1, 0, 0, 0, 1), (0, 0, 1, 1, 0),
    (3, 0, 1, 1, 1), (3, 1, 0, 1, 1), (0, 1, 0, 0, 0), (1, 1, 0, 1, 1), (2, 0, 1, 1, 0),
    (2, 0, 0, 1, 1), (2, 1, 1, 0, 1), (0, 0, 0, 0, 1), (2, 0, 1, 0, 1), (0, 0, 0, 1, 1),
)

# For each of the 32 words of a 128-byte line: the address bits that choose the mode, highest
# weight first, then the modes in that order. None: not seen in the official firmware.
RULES = (
    ((), (0,)), ((), (1,)), ((), (2,)), ((), (2,)), ((), (3,)), ((), (3,)), ((), (4,)), ((18,), (5, 1)),
    ((), (6,)), ((), (7,)), ((), (7,)), ((), (0,)), ((), (3,)), ((), (5,)), ((), (7,)), ((), (0,)),
    ((9, 12), (4, 0, 3, 2)), ((9,), (3, 1)), ((7, 9), (9, 3, 12, 4)), ((7, 9), (13, 5, 0, 4)),
    ((7,), (4, 12)), ((7,), (11, 10)), ((), (8,)), ((), (0,)),
    ((17, 18), (10, 9, 14, None)),
    ((16, 17, 18), (0, 11, 2, None, 13, 6, 0, None)),
    ((16, 17, 18), (2, 3, 7, None, 0, 1, 11, None)),
    ((14, 16, 17), (4, 0, 12, 8, 3, 2, 9, 7)),
    ((13, 14, 16), (3, 2, 1, 0, 4, 0, 5, 13)),
    ((12, 13, 14), (10, 1, 9, 3, 14, 5, 12, 4)),
    ((12, 13, 14), (2, 3, 7, 9, 0, 1, 11, 10)),
    ((12, 13), (3, 2, 9, 7)),
)


def swap(word: int) -> int:
    return int.from_bytes(word.to_bytes(4, "little"), "big")


def mode(address: int) -> tuple:
    bits, modes = RULES[address >> 2 & 31]
    index = 0
    for bit in bits:
        index = index << 1 | address >> bit & 1
    if not 0 <= address < END or modes[index] is None:
        raise ValueError(f"unknown encryption at 0x{address:06X}")
    return MODES[modes[index]]


def mask(address: int) -> tuple:
    """What the encrypted word is combined with, and whether the bytes of the plain one are reversed."""
    key, key_bytes, key_bits, address_bytes, word_bytes = mode(address)
    value = swap(KEYS[key]) if key_bytes else KEYS[key]
    if key_bits:
        value ^= 0xFFFFFFFF
    return value ^ (swap(address) if address_bytes else address), word_bytes


def _convert(data: bytes, encrypting: bool, base: int) -> bytes:
    if len(data) % 4:
        raise ValueError("the program must be made of whole 32-bit words")
    words = []
    for index, word in enumerate(struct.unpack(f"<{len(data) // 4}I", data)):
        value, word_bytes = mask(base + 4 * index)
        if encrypting:
            words.append((swap(word) if word_bytes else word) ^ value)
        else:
            words.append(swap(word ^ value) if word_bytes else word ^ value)
    return struct.pack(f"<{len(words)}I", *words)


def encrypt(program: bytes) -> bytes:
    return _convert(program, True, BASE)


def decrypt(program: bytes, base: int = BASE) -> bytes:
    return _convert(program, False, base)


def kind(program: bytes):
    """Tells a plain TK11 program from an encrypted one; None for anything else."""
    header = program[:0x100]
    if len(header) == 0x100:
        if header[0x9C:0xA0] == MAGIC:
            return "plain"
        if decrypt(header)[0x9C:0xA0] == MAGIC:
            return "encrypted"
    return None


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} IMAGE", file=sys.stderr)
        return 2

    source = Path(sys.argv[1])
    program = source.read_bytes()
    errors = check(program)
    for error in errors:
        print(f"code_key: {error}", file=sys.stderr)
    if errors:
        return 1

    program += b"\xff" * (-len(program) % 256)     # whole blocks: flash.py has nothing to add
    encrypted = encrypt(program)
    target = source.with_suffix(".boot5.bin")
    target.write_bytes(encrypted)
    print(f"{target}: {len(encrypted)} bytes, only for a 4.x or 5.x bootloader")
    return 0


if __name__ == "__main__":
    sys.exit(main())
