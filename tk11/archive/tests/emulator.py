"""Builds sources/radio.c, a whole TK11 for the computer, and runs it in Docker."""

import atexit
import os
import pty
import random
import re
import struct
import subprocess
import sys
import threading
import time
import tty
import zlib
from pathlib import Path

from common import ROOT, STRINGS, compiled, features

sys.path.append(str(ROOT / "tk11/tools"))
import code_key

DOCKER = "uvk1-uvk5v3"
KEYS = {**{str(n): n for n in range(10)}, "MENU": 10, "UP": 11, "DOWN": 12, "EXIT": 13, "STAR": 14, "F": 15, "PTT": 16,
        "SIDE2": 17, "SIDE1": 18}
CPU = "-mcpu=cortex-m3 -mthumb"
SWITCHED_OFF, POWER_CUT, RESTARTED = 0, 5, 9
PROGRAM, PROGRAM_END = 0x8000, 0x37000
PROGRAM_SIZE = 0x20000                      # what the firmware believes about itself


def docker(work: Path, *command, **options) -> list:
    variables = [part for name, value in options.items() for part in ("-e", f"{name}={value}")]
    return ["docker", "run", "--rm", "-i", *variables, "-v", f"{ROOT}:/src:ro", "-v", f"{work}:/work", "-w", "/work", DOCKER,
            *map(str, command)]


containers, starting = {}, threading.Lock()


def inside(work: Path, *command, **options) -> list:
    """The same, but in one container for all the commands: they start sooner."""
    with starting:
        if work not in containers:
            started = subprocess.run(["docker", "run", "--rm", "-d", "-v", f"{work}:/work", "-w", "/work", DOCKER, "sleep", "3600"],
                                     check=True, capture_output=True, text=True)
            containers[work] = started.stdout.strip()
            atexit.register(subprocess.run, ["docker", "rm", "-f", containers[work]], capture_output=True)
    variables = [part for name, value in options.items() for part in ("-e", f"{name}={value}")]
    return ["docker", "exec", *variables, containers[work], *map(str, command)]


def build(work: Path, preset: str = "Fusion") -> None:
    """All the sources of the last firmware, with the same options, and radio.c around them."""
    (work / "objects").mkdir()
    (work / "names.h").write_text("".join(f'#define {name} "{value}"\n' for name, value in STRINGS.items()))
    sources = [file["file"].removeprefix("/src/") for file in compiled(preset) if file["file"].endswith(".c")]
    assert len(sources) > 40
    options = " ".join(f"-D{name}" for name in features(preset))
    compile_c = (f"arm-none-eabi-gcc {CPU} -Os -g1 -std=gnu11 -w -ffunction-sections -fdata-sections "
                 f"-fno-tree-loop-distribute-patterns {options} "
                 "-DPRINTF_INCLUDE_CONFIG_H -DALERT_TOT=10 -DSQL_TONE=550 -include /work/names.h "
                 "-include /src/tk11/archive/tests/sources/radio.h -I/src/App -I/src/Core/Inc -isystem /src/Drivers/CMSIS/Include")
    lines = [f"{compile_c} -c /src/{source} -o objects/{source.replace('/', '_')}.o"
             for source in [*sources, "tk11/archive/tests/sources/radio.c"]]
    # Each write to a radio chip also goes to radio.c: see BUS
    driver = (ROOT / "App/driver/bk4829.c").read_text()
    name = "static void Bus_Write(uint32_t Chip, uint8_t Register, uint16_t Data)\n{\n"
    assert driver.count(name) == 1
    driver = driver.replace(name, f"extern void RADIO_Bus(int, int, int);\n{name}    RADIO_Bus(Chip == RX1, Register, Data);\n")
    name = "uint16_t BK4819_ReadRegister(BK4819_REGISTER_t Register)\n{\n"
    assert driver.count(name) == 1
    driver = driver.replace(name, f"extern uint16_t RADIO_Read(uint8_t);\n{name}"
                            "    if (Register == 0x0C || Register == 2 || Register == 0x31 || Register == 0x64) return RADIO_Read(Register);\n")
    (work / "bk4829.c").write_text(driver)
    lines = [line.replace("-c /src/App/driver/bk4829.c", "-c /work/bk4829.c") for line in lines]
    lines += [f"arm-none-eabi-gcc {CPU} {options} -c /src/Core/Src/{name}.S -o objects/{name}.o" for name in ("appcall", "ramprobe")]
    (work / "compile.txt").write_text("\n".join(lines) + "\n")
    link = (f"arm-none-eabi-gcc {CPU} -static -nostartfiles --specs=nano.specs -Wl,--gc-sections -Wl,-e,_start "
            "-Wl,--no-warn-rwx-segment -Wl,-Ttext-segment=0x10000000 -Wl,--section-start=.app_overlay=0x20000280 "
            "-Wl,--wrap=SYSTICK_DelayUs,--wrap=APP_Update,--wrap=SCHEDULER_GetTick1ms "
            "-Wl,--defsym=_Min_Heap_Size=0,--defsym=_Min_Stack_Size=0x2000,--defsym=_ebss=0x20006000,"
            f"--defsym=_app_overlay=0x20000280,--defsym=_eflash_used={PROGRAM + PROGRAM_SIZE:#x},--defsym=_sdata=0x20003280 objects/*.o -o radio")
    subprocess.run(docker(work, "bash", "-c", f"xargs -P8 -I@ sh -c @ < compile.txt && {link}"), check=True)
    # The encryption of the radios with a 5.x bootloader, from the tool that was tried on one
    (work / "cipher").write_bytes(b"".join(struct.pack("<2I", *reversed(code_key.mask(a))) for a in range(PROGRAM, PROGRAM_END, 4)))


def build_app(work: Path, name: str, source: str, needs: int = 0, flags: int = 0) -> Path:
    """A small app of our own, packed like those of the UV-K1."""
    (work / f"{name}.c").write_text(source)
    (work / "app.ld").write_text("SECTIONS { . = 0x20000280; .all : { KEEP(*(.text.app_main)) *(.text* .rodata* .data* .bss* COMMON) } "
                                 "/DISCARD/ : { *(.ARM.* .comment) } }")
    subprocess.run(docker(work, "bash", "-c", "arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -nostdlib -ffreestanding -ffunction-sections "
                          f"-I/src/App/apps {name}.c -T app.ld -Wl,--no-warn-rwx-segment -o {name}.elf && "
                          f"arm-none-eabi-objcopy -O binary {name}.elf {name}.raw"), check=True)
    code = (work / f"{name}.raw").read_bytes()
    code += bytes(-len(code) % 4)
    header = struct.pack("<4sHBBIIHH16s16sIIHH", b"FAP1", 2, 1, 1, len(code), zlib.crc32(code), 0, 1 | flags, name.encode(), b"1.0",
                         0x20000280, needs, 0, 0)
    (work / f"{name}.app").write_bytes(header + code)
    return work / f"{name}.app"


class Run:
    """The radio from the moment it is switched on: a flash, then what happens."""

    def __init__(self, work: Path, flash: bytes, events: list, name: str = "run", **options):
        folder = work / name
        folder.mkdir(exist_ok=True)
        (folder / "flash.bin").write_bytes(flash)
        lines, self.shots = [], {}
        for time, what, *more in events:
            if what == "key":
                button = more[0]
                duration = more[1] if len(more) > 1 else 100
                if button in ("PTT1", "PTT2"):
                    lines.append(f"{time} ptt {button[-1]} {duration}")
                else:
                    lines.append(f"{time} key {KEYS[button]} {duration}")
            elif what in ("irq", "mic"):
                lines.append(f"{time} {what} {more[0]}")
            elif what in ("burst", "break"):
                lines.append(f"{time} {what}")
            elif what == "shot":
                self.shots[more[0]] = folder / f"{more[0]}.lcd"
                lines.append(f"{time} shot /work/{name}/{more[0]}.lcd")
            else:
                lines.append(f"{time} off")
        (folder / "scenario").write_text("\n".join(lines) + "\n")
        done = subprocess.run(inside(work, "./radio", f"{name}/flash.bin", f"{name}/scenario", **options), capture_output=True, text=True)
        self.code, self.log = done.returncode, done.stderr
        self.flash = (folder / "flash.bin").read_bytes()
        self.shots = {key: path.read_bytes() for key, path in self.shots.items() if path.exists()}
        self.crashes = int(re.search(r"crashes=(\d+)", self.log)[1])


class Cable:
    """The radio on the main screen with its cable: `port` is a serial port for the tools. With `restarts`, it
    starts again when a tool restarts it; otherwise it stays off."""

    def __init__(self, work: Path, flash: bytes, name: str = "cable", noise: int = 0, late: int = 0, restarts: bool = False, **options):
        folder = work / name
        folder.mkdir(exist_ok=True)
        self.file = folder / "flash.bin"
        self.file.write_bytes(flash)
        (folder / "scenario").write_text("")
        self.command = docker(work, "./radio", f"{name}/flash.bin", f"{name}/scenario", "serial", FAST=8, **options)
        self.restarts, self.starts = restarts, 0
        self.start()
        self.pty, slave = pty.openpty()
        tty.setraw(slave)
        self.port, self.noise, self.late, self.random = os.ttyname(slave), noise, late, random.Random(1)
        threading.Thread(target=self.copy, args=(lambda: os.read(self.pty, 4096), self.receive), daemon=True).start()
        threading.Thread(target=self.answer, daemon=True).start()

    def start(self) -> None:
        self.radio = subprocess.Popen(self.command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        assert self.radio.stderr.readline() == b"ready\n"     # however long the start takes on this computer
        self.starts += 1

    def receive(self, data: bytes) -> None:
        try:
            self.radio.stdin.write(data)
        except BrokenPipeError:
            if not self.restarts:       # otherwise lost: the radio is starting
                raise

    def answer(self) -> None:
        self.copy(lambda: self.radio.stdout.read(4096), lambda d: os.write(self.pty, d))
        while self.restarts and self.radio.wait() == RESTARTED:
            self.start()
            self.copy(lambda: self.radio.stdout.read(4096), lambda d: os.write(self.pty, d))

    def copy(self, read, write) -> None:
        try:
            while data := read():
                if self.late and not self.random.randrange(self.late):     # an answer comes after the tool gave up
                    time.sleep(0.7)
                if self.noise:      # one byte in `noise` is lost or damaged
                    data = b"".join(bytes([b]) if self.random.randrange(self.noise) else self.random.choice((b"", bytes([b ^ 16]))) for b in data)
                write(data)
        except OSError:
            pass

    def unplug(self) -> bytes:
        """Switches the radio off, returns its flash."""
        self.radio.stdin.close()
        self.log = self.radio.stderr.read().decode()
        self.code = self.radio.wait()
        return self.file.read_bytes()


def picture(shots: list, output: Path, scale: int = 3, per_row: int = 4) -> None:
    """Screens side by side, in a PNG file."""
    gap, rows = 6, -(-len(shots) // per_row)
    width, height = per_row * (128 * scale + gap) + gap, rows * (64 * scale + gap) + gap
    pixels = [bytearray([90] * width) for _ in range(height)]
    for number, shot in enumerate(shots):
        left, top = gap + number % per_row * (128 * scale + gap), gap + number // per_row * (64 * scale + gap)
        for y in range(64):
            line = b"".join((b"\x10" if shot[y // 8 * 128 + x] >> y % 8 & 1 else b"\xe8") * scale for x in range(128))
            for i in range(scale):
                pixels[top + y * scale + i][left:left + 128 * scale] = line
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    output.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0))
                       + chunk(b"IDAT", zlib.compress(b"".join(b"\0" + bytes(p) for p in pixels))) + chunk(b"IEND", b""))
