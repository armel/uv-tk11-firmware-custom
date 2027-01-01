#!/usr/bin/env python3
"""Measures the real speed of the serial port of a TK11 that runs Fusion.

Fusion runs on the internal RC oscillator of the chip, whose frequency changes from one chip to
another. Up to v8.0.0 it sets the port as if that were exactly 48 MHz, so the speed of the port
changes too: too far from 38400 bauds, the computer and the radio no longer understand each
other (3.5 % on a TK11(8): 10 answers out of 40). Since v8.0.1 it measures the oscillator against the
32 kHz crystal when it starts: 0.1 % on a TK11(5) and a TK11(8).

This tool asks the radio who it is and counts the answers, then times long answers (it reads
the start of the flash memory and forgets it) to find the real speed of the radio. Nothing is
written to the radio. Start it with the radio switched on normally, not in bootloader mode, and
close UV Studio first. The original firmware does not answer it: without Fusion in the radio,
the result means nothing.

--sweep asks the question at speeds around 38400 bauds instead. Many cables cannot give these
speeds: no answer at 1 % from the nominal one, on both sides, tells about the cable only.

Without any answer, it then listens while the radio is switched off and on again: Fusion sends
its name when it starts. That tells whether the radio fails to send or to receive.

    tk11/flash/.venv/bin/python tk11/tools/serial_speed.py -p /dev/cu.usbserial-XXXX
"""

import argparse
import statistics
import struct
import sys
import time

from backup_factory import Radio, RadioError, serial

NOMINAL = 38400
SPAN = 12                   # percent, on both sides: the chip itself allows for 10
TRIES = 10                  # questions at each speed: some answers may be lost
QUESTIONS = 40              # questions at the nominal speed
TIMEOUT = 0.2               # an answer takes about 50 ms
READ_SIZE = 128             # the longest answer of the radio, 147 bytes in all: 38 ms
READS, READ_TRIES = 20, 120 # answers to time, and requests sent at most to get them
RIGHT, WRONG = 2, 3         # percent: below, the speed is good; above, it explains lost bytes
LISTEN = 30                 # seconds
BANNER = b"UV-K5 Firmware, "    # sent by Fusion when it starts, see App/version.c


def ask(port, percent: int, tries: int) -> tuple:
    """Number of answers at that speed, and the name the radio gives."""
    port.baudrate = round(NOMINAL * (100 + percent) / 100)
    answers, name = 0, None
    for _ in range(tries):
        time.sleep(0.03)            # the end of an answer at the previous speed
        port.reset_input_buffer()
        radio = Radio(port)         # its buffer starts empty
        radio.send(0x0514, struct.pack("<I", radio.session))
        for data in radio.receive(0x0515, TIMEOUT):
            answers += 1
            name = data[:16].split(b"\0")[0].decode("ascii", "replace")
            break
    return answers, name


def measure(port, span: int = SPAN, tries: int = TRIES) -> tuple:
    """Answers for each speed, in percent from the nominal one, and the name of the radio."""
    results, found = {}, None
    for percent in range(-span, span + 1):
        results[percent], name = ask(port, percent, tries)
        found = found or name
        mark = "  <- speed of UV Studio and CHIRP" if percent == 0 else ""
        print(f"{percent:+4} %  {port.baudrate:6} bauds  {results[percent]}/{tries} {'#' * results[percent]}{mark}",
              flush=True)
    return results, found


def middle(results: dict, tries: int = TRIES):
    """Centre of the speeds that always work, or of those that work at all; None without any."""
    good = [p for p, n in results.items() if n == tries] or [p for p, n in results.items() if n]
    return (min(good) + max(good)) / 2 if good else None


def rate(points: list) -> float:
    """Bytes per second, from (time, bytes received so far): slope of the closest line."""
    t0 = sum(t for t, _ in points) / len(points)
    n0 = sum(n for _, n in points) / len(points)
    return (sum((t - t0) * (n - n0) for t, n in points) /
            sum((t - t0) ** 2 for t, _ in points))


def timed_read(port, radio):
    """Real speed of one long answer, in bauds; None if it is missing or damaged."""
    port.reset_input_buffer()
    radio.buffer = b""
    radio.send(0x0738, struct.pack("<IHI", 0, READ_SIZE, radio.session))
    points, size = [], READ_SIZE + 19       # 4 + 4 + 7 bytes before the data, 4 after
    deadline = time.monotonic() + TIMEOUT
    while len(radio.buffer) < size and time.monotonic() < deadline:
        data = port.read(port.in_waiting or 1)
        if data:
            radio.buffer += data
            points.append((time.monotonic(), len(radio.buffer)))
    body = radio.next_frame()
    if body is None or len(body) != READ_SIZE + 11 or body[:2] != b"\x39\x07":
        return None
    points.pop()                            # a cable may hold the last bytes back for a while
    return rate(points) * 10 if len(points) >= 3 else None


def real_speed(port) -> list:
    """Speeds of the long answers, in bauds; empty if the radio gave none."""
    port.baudrate = NOMINAL
    radio = Radio(port)
    try:
        radio.connect()                     # opens the session that the reads need
    except RadioError:
        return []
    speeds = []
    for _ in range(READ_TRIES):
        speed = timed_read(port, radio)
        if speed:
            speeds.append(speed)
        if len(speeds) == READS:
            break
    return speeds


def verdict(speeds: list) -> str:
    if len(speeds) < 3:
        return "Real speed: unknown, too few long answers."
    mean = statistics.mean(speeds)
    doubt = 2 * statistics.stdev(speeds) / len(speeds) ** 0.5
    error = (mean / NOMINAL - 1) * 100
    text = (f"Real speed: {mean:.0f} bauds, {error:+.1f} % (give or take {doubt / NOMINAL * 100:.1f}), "
            f"from {len(speeds)} answers\n")
    if abs(error) <= RIGHT:
        return text + "The speed is right. If answers are missing above, they have another cause."
    if abs(error) >= WRONG:
        return text + "The speed is wrong enough to lose bytes: the oscillator is the likely cause."
    return text + "Between the two: compare with a radio that works."


def listen(port, seconds: float = LISTEN) -> bytes:
    """What the radio sends by itself at the nominal speed, until the name of Fusion is complete."""
    port.baudrate = NOMINAL
    port.reset_input_buffer()
    received, end = b"", time.monotonic() + seconds
    while time.monotonic() < end:
        received += port.read(port.in_waiting or 1)
        start = received.find(BANNER)
        if start >= 0 and b"\n" in received[start:]:
            break
    return received


def explain(received: bytes) -> str:
    """What to think of a radio that answered nothing, from what it sent when it started."""
    start = received.find(BANNER)
    if start >= 0:
        text = received[start:].split(b"\r")[0].decode("ascii", "replace")
        return (f"Heard: {text}\nFusion sends well enough to be read at {NOMINAL} bauds: "
                "the radio does not receive, or does not handle, what the computer sends.")
    if received:
        return (f"Heard {len(received)} bytes that are not the name of Fusion: {received[:32].hex(' ')}\n"
                "Another firmware, or Fusion at a speed that is too far from the right one.")
    return ("Nothing heard. If Fusion did start meanwhile, it does not send anything on this line.\n"
            "If the radio runs the original firmware, this is no result: flash Fusion first.")


def sweep(port) -> None:
    results, name = measure(port)
    centre = middle(results)
    print(f"\nRadio: {name}")
    if centre is None:
        print("No answer at any speed.")
    elif [p for p, n in results.items() if n] == [0]:
        print(f"Answers at {NOMINAL} bauds only: this cable cannot give the other speeds.")
    else:
        print(f"Centre: {centre:+.1f} %, about {NOMINAL * (1 + centre / 100):.0f} bauds")


def main() -> int:
    parser = argparse.ArgumentParser(description="Measures the speed of the serial port of a TK11, without writing to it.")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("--sweep", action="store_true", help="ask at speeds around the nominal one; not all cables can")
    args = parser.parse_args()

    try:
        with serial.Serial(args.port, NOMINAL, timeout=0.02) as port:
            if args.sweep:
                sweep(port)
                return 0
            answers, name = ask(port, 0, QUESTIONS)
            if answers:
                print(f"Radio: {name}")
                print(f"Answers at {NOMINAL} bauds: {answers} out of {QUESTIONS}", flush=True)
                print(verdict(real_speed(port)))
                return 0
            print(f"No answer out of {QUESTIONS}. Does this radio run Fusion? The original firmware never answers.\n"
                  f"Now listening for {LISTEN} s: switch the radio off, then on again, normally.", flush=True)
            print(explain(listen(port)))
            return 1
    except KeyboardInterrupt:
        print("\nserial_speed: interrupted", file=sys.stderr)
        return 1
    except (OSError, ValueError) as error:
        print(f"\nserial_speed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
