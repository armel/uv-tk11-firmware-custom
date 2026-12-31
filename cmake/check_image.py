#!/usr/bin/env python3
"""Checks the parts of a TK11 image the 6.x bootloader relies on."""

import struct
import sys

FLASH_ORIGIN = 0x8000
FLASH_SIZE = 188 * 1024     # a multiboot slot, see App/driver/flash_layout.h
RAM_ORIGIN = 0x20000000
RAM_SIZE = 32 * 1024


def check(image: bytes) -> list[str]:
    if len(image) < 0x100:
        return ["image shorter than its header"]

    errors = []
    if len(image) > FLASH_SIZE:
        errors.append(f"image too large: {len(image)} bytes, {FLASH_SIZE} at most")

    vectors = struct.unpack_from("<32I", image, 0)
    if not RAM_ORIGIN < vectors[0] <= RAM_ORIGIN + RAM_SIZE:
        errors.append(f"stack pointer outside the RAM: {vectors[0]:#010x}")

    for number, vector in enumerate(vectors[1:], 1):
        if 7 <= number <= 10 or number == 13:
            continue  # reserved by the Cortex-M3
        address = vector & ~1
        if not vector & 1 or not FLASH_ORIGIN + 0x100 <= address < FLASH_ORIGIN + len(image):
            errors.append(f"vector {number} does not point to code: {vector:#010x}")

    if image[0x80:0x8C] != b"\xff" * 12:
        errors.append("image size and reserved fields must stay blank (0x80)")
    if image[0x8C:0x98] != bytes.fromhex("00001000 00001a00 12020001"):
        errors.append("wrong data addresses or SDK version (0x8C)")
    if image[0x98:0x9C] != b"\xff" * 4:
        errors.append("the CRC field must stay blank (0x98)")
    if image[0x9C:0xA0] != struct.pack("<I", 0xB0BEBDC9):
        errors.append("missing magic word (0x9C)")

    return errors


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} IMAGE", file=sys.stderr)
        return 2

    with open(sys.argv[1], "rb") as file:
        errors = check(file.read())

    for error in errors:
        print(f"check_image: {error}", file=sys.stderr)

    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
