#!/usr/bin/env python3
"""Exercise the actual Fusion POCSAG RX 1.0 binary, TK11 TIMER0 driver and FSK
adapter together. Requires the local Docker image and ./compile-app.sh pocsagrx.
The radio model starts at hardware sync, so this cannot test RF sensitivity.
--probe also exercises acquisition from the alternating preamble (key 5).
"""
import struct
import subprocess
import sys
import zlib
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "App/apps/pocsagrx/test"))
import pocsag

probe = "--probe" in sys.argv
app = (ROOT / "build/Apps/POCSAGRX.app").read_bytes()
size, crc, entry = struct.unpack_from("<IIH", app, 8)
assert app[20:30] == b"POCSAG RX\0" and app[36:40] == b"1.0\0" and not entry
code, assets = app[64:64 + size], app[64 + size:]
assert zlib.crc32(code) == crc and len(code) <= 4096 and len(assets) <= 256
stream = bytearray(code.ljust(4096, b"\0") + assets.ljust(256, b"\0"))
cases = []


def add(name, pages, invert=False, error=False, screen=11000, offset=0, limit=None, sample_cycles=1450,
        preamble=0, sync_errors=0, missing_irq=False):
    # The modem recognises and consumes the first sync. Subsequent syncs
    # appear in the FIFO. Eight zero bytes stand for noise at carrier loss.
    data = b""
    if pages:
        words = pocsag.batches(pages)
        if preamble:
            words[0] ^= sync_errors
        else:
            words = words[1:]
        if error:
            words[2] ^= 0x10000
        data = b"".join(struct.pack(">I", w ^ (0xffffffff if invert else 0)) for w in words)
        if preamble:
            bits = ("01" if invert else "10") * preamble
            bits = bits[:preamble] + "".join(f"{b:08b}" for b in data)
            bits += "0" * (-len(bits) % 8)
            data = int(bits, 2).to_bytes(len(bits) // 8, "big")
        data += bytes(-len(data) % 8 + 8)
        data = data[:limit]
    stream.extend(struct.pack("<IIIII", len(data), 48 * (580000 + offset), screen, sample_cycles,
                              bool(preamble) | (missing_irq << 1)))
    stream.extend(data)
    cases.append((name, [] if (limit is not None and limit < 64) or sync_errors.bit_count() > 2 else pages))


add("silence", [])
add("incomplete batch", [(123456, 3, "TRUNCATED")], limit=40)
add("no data after final batch", [(123456, 3, "END")], limit=64)
for invert in (False, True):
    for name, pages in [
        ("short", [(123456, 3, "TK11")]),
        ("numeric", [(123457, 0, "1234-56")]),
        ("two pages", [(123456, 3, "FUSION"), (123461, 3, "TEST")]),
        ("multiple batches", [(123463, 3, "TK11 " * 15 + "TEST")]),
    ]:
        add(name + (" inverted" if invert else ""), pages, invert)
add("one flipped bit", [(123456, 3, "CORRECTION")], error=True)
add("slow screen", [(123456, 3, "SCREEN")], screen=300000)
# listen() expects a sample every 5000 cycles. Include the 420 cycles
# charged for each clock read and cross that budget even without IRQs.
add("late samples during sync", [(123456, 3, "TIMING")], sample_cycles=5350)
add("late samples across batches", [(123463, 3, "TIMING " * 9 + "END")], sample_cycles=6000)
add("late samples and redraw", [(123463, 3, "TIMING " * 9 + "END")],
    invert=True, screen=30000, offset=20000, sample_cycles=4800)
for i in range(10):
    add(f"phase {i}", [(123459, 3, "SAME APP ON THREE RADIOS")], offset=i * 4900, screen=i * 1600)
if probe:
    for i in range(16):
        add(f"preamble, sync offset {i}", [(123456, 3, "SOFT SYNC")], preamble=544+i,
            invert=bool(i & 1), sync_errors=(0, 0x80000000, 0x100008)[i % 3])
    add("FIFO without sync IRQ", [(123456, 3, "FIFO")], preamble=560, missing_irq=True)
    add("preamble, inverted multiple batches", [(123463, 3, "TEST " * 15 + "END")],
        preamble=559, invert=True)
    add("corrupt sync rejected", [(123456, 3, "NO")], preamble=560, sync_errors=0x100101)
stream.extend(b"\xff" * 4)

cmd = """arm-none-eabi-gcc -std=gnu11 -mcpu=cortex-m3 -mthumb -Os -Wall -Wextra -Wno-unused-parameter -Wno-old-style-declaration \
    -DENABLE_FEAT_F4HWN_OVERLAY_APPS -IApp -ICore/Inc -isystem Drivers/CMSIS/Include \
    -static -nostartfiles --specs=nano.specs --specs=nosys.specs -Wl,-e,_start,-Ttext-segment=0x10000000 \
    tk11/archive/tests/sources/pocsag.c App/apps/pocsag_rx.c App/driver/bk_fsk.c -o /tmp/pocsag &&
    /tmp/pocsag"""
if probe:
    cmd = cmd.replace("-std=gnu11", "-std=gnu11 -DTK11_POCSAG_PROBE -ffunction-sections -Wl,--gc-sections")
result = subprocess.run(["docker", "run", "--rm", "--pull=never", "--network", "none", "-i",
                         "-v", f"{ROOT}:/src:ro", "-w", "/src", "uvk1-uvk5v3:latest", "bash", "-c", cmd],
                        input=stream, stdout=subprocess.PIPE, timeout=100)
if result.returncode:
    sys.exit(f"ARM harness returned {result.returncode} (see CHECK line in sources/pocsag.c)")
out, good = result.stdout, True
for name, expected in cases:
    n, = struct.unpack_from("<I", out)
    out = out[4:]
    got = []
    for _ in range(n):
        ric, = struct.unpack_from("<I", out)
        assert struct.unpack_from("<h", out, 12)[0] == -85, "expected RSSI at hardware sync"
        got.append((ric, out[14], out[17:17 + out[16]].decode("ascii", "replace")))
        out = out[100:]
    good &= got == expected
    print("ok  " if got == expected else "FAIL", name, "" if got == expected else repr(got))
assert not out
sys.exit(0 if good else 1)
