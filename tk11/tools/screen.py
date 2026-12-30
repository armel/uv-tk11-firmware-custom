#!/usr/bin/env python3
"""Saves the screen of the radio, sent over the cable as for K5Viewer, overlay apps included.

The radio must run this port of Fusion, switched on normally. Nothing is written to it: this tool
only says that it is there, once a second. Press Enter to take the screen.

    tk11/flash/.venv/bin/python tk11/tools/screen.py -p /dev/cu.usbserial-XXXX

With --record, it saves each new screen until Enter is pressed: one line each, the time then the
64 rows of 16 bytes in hexadecimal, the dot on the left in bit 0.
"""

import argparse
import os
import sys
import threading
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial is missing: see README.md, Flash")

WIDTH, HEIGHT = 128, 64
CHUNKS = 128                # of 8 bytes, 64 dots of one row each
HERE = b"\x55\xaa\x00\x00"  # what K5Viewer sends to say that it listens
SILENCE = 20                # seconds without it, and the radio starts again with a whole screen
OUTPUTS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "archive", "outputs")


class Screen:
    """Puts together the pieces of the screen: AA 55 02, a length, then a number and 8 bytes for each."""

    def __init__(self):
        self.buffer = b""
        self.chunks = {}

    def feed(self, data: bytes) -> bool:
        """True once at least one packet was read."""
        self.buffer += data
        read = False
        while (start := self.buffer.find(b"\xaa\x55\x02")) >= 0:
            self.buffer = self.buffer[start:]
            if len(self.buffer) < 5:
                break
            size = int.from_bytes(self.buffer[3:5], "big")
            if size % 9 or size > 9 * CHUNKS:
                self.buffer = self.buffer[2:]
                continue
            if len(self.buffer) < size + 6:
                break
            body = self.buffer[5:size + 5]
            pieces = [body[i:i + 9] for i in range(0, size, 9)]
            if self.buffer[size + 5] != 0x0A or any(piece[0] >= CHUNKS for piece in pieces):
                self.buffer = self.buffer[2:]
                continue
            self.chunks.update((piece[0], piece[1:]) for piece in pieces)
            self.buffer = self.buffer[size + 6:]
            read = True
        else:
            self.buffer = self.buffer[-2:]
        return read

    def whole(self) -> bool:
        return len(self.chunks) == CHUNKS

    def dots(self) -> list[list[bool]]:
        rows = []
        for y in range(HEIGHT):
            row = self.chunks[2 * y] + self.chunks[2 * y + 1]
            rows.append([bool(row[x >> 3] >> (x & 7) & 1) for x in range(WIDTH)])
        return rows


def braille(rows: list[list[bool]]) -> str:
    """64 characters by 16: fits in any terminal."""
    places = [(0, 0, 1), (1, 0, 2), (2, 0, 4), (0, 1, 8), (1, 1, 16), (2, 1, 32), (3, 0, 64), (3, 1, 128)]
    return "\n".join("".join(chr(0x2800 + sum(bit for dy, dx, bit in places if rows[y + dy][x + dx]))
                             for x in range(0, WIDTH, 2)) for y in range(0, HEIGHT, 4))


def plain(rows: list[list[bool]]) -> str:
    """One character a dot, for the file."""
    return "\n".join("".join("#" if dot else "." for dot in row) for row in rows) + "\n"


def capture(port, asked: threading.Event, wait: float = SILENCE) -> Screen | None:
    """Follows the screen until asked, or None if the radio sends nothing."""
    screen, told, begun, heard = Screen(), 0.0, time.monotonic(), False
    quiet_until = 0.0
    while True:
        now = time.monotonic()
        if now >= quiet_until and now - told >= 1:
            told = now
            port.write(HERE)
        got = screen.feed(port.read(port.in_waiting or 1))
        if got and now >= quiet_until and not heard:
            heard = True
            begun = now
            print("✅ The radio sends its screen", flush=True)
        if heard and not screen.whole() and now - begun > 3 and now >= quiet_until:
            print(f"⏳ Only a part of it: it was sent to someone else just before. Wait {wait:.0f} seconds", flush=True)
            quiet_until, heard, begun = now + wait, False, now + wait
        if asked.is_set() and screen.whole():
            return screen
        if not heard and now - begun > 15:
            return None


def record(port, asked: threading.Event, file) -> int:
    """Writes each new screen until asked. Gives their number."""
    screen, told, last, count = Screen(), 0.0, b"", 0
    while not asked.is_set():
        if time.monotonic() - told >= 1:
            told = time.monotonic()
            port.write(HERE)
        if not screen.feed(port.read(port.in_waiting or 1)) or not screen.whole():
            continue
        rows = b"".join(screen.chunks[i] for i in range(CHUNKS))
        if rows == last:
            continue
        last = rows
        now = time.time()
        file.write(f"{time.strftime('%H:%M:%S', time.localtime(now))}.{int(now * 1000) % 1000:03} {rows.hex()}\n")
        file.flush()
        print(f"📺 {'First screen: the radio is there' if not count else f'New screen: {count}'}", flush=True)
        count += 1
    return count


def main() -> int:
    parser = argparse.ArgumentParser(description="Saves the screen of the radio")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("--record", action="store_true", help="save each new screen until Enter is pressed")
    args = parser.parse_args()
    asked = threading.Event()

    print("\n=== 📺 Screen of the TK11 ===")
    try:
        with serial.Serial(args.port, 38400, timeout=0.05) as port:
            print(f"👉 Press Enter to {'stop' if args.record else 'take the screen, Ctrl-C to quit'}", flush=True)
            threading.Thread(target=lambda: (sys.stdin.readline(), asked.set()), daemon=True).start()
            if args.record:
                path = os.path.relpath(os.path.join(OUTPUTS, time.strftime("%Y%m%d-%H%M%S-screens.txt")))
                with open(path, "x") as file:
                    count = record(port, asked, file)
                print(f"💾 {path}: {count} screens" if count else "❌ Nothing received. Is the radio on, with nothing else on the cable?")
                return 0 if count else 1
            screen = capture(port, asked)
    except serial.SerialException as error:
        print(f"❌ {error}")
        return 1
    except KeyboardInterrupt:
        print("\nNothing saved")
        return 1
    if screen is None:
        print("❌ Nothing received. Is the radio on, in normal mode, and the cable fully plugged in?")
        return 1
    rows = screen.dots()
    path = os.path.relpath(os.path.join(OUTPUTS, time.strftime("%Y%m%d-%H%M%S-screen.txt")))
    with open(path, "x") as file:
        file.write(plain(rows))
    print(braille(rows))
    print(f"💾 {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
