"""What the tests share: paths, options of the firmware, compilation."""

import json
import atexit
import binascii
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
APP = ROOT / "App"
SOURCES = Path(__file__).resolve().parent / "sources"
DUMPS = ROOT / "tk11/archive/dumps"

# The version that CMake gives to the firmware
VERSION = next(preset["cacheVariables"]["VERSION_STRING_2"]
               for preset in json.loads((ROOT / "CMakePresets.json").read_text())["configurePresets"]
               if "VERSION_STRING_2" in preset.get("cacheVariables", {}))

STRINGS = {"AUTHOR_STRING": "EGZUMER+F4HWN", "AUTHOR_STRING_1": "EGZUMER", "AUTHOR_STRING_2": "F4HWN",
           "BUILD_COMMIT": "nogit", "EDITION_STRING": "Fusion", "DISPLAY_VERSION_STRING_2": VERSION,
           "VERSION_STRING": VERSION, "VERSION_STRING_1": "v0.22", "VERSION_STRING_2": VERSION}


def work_dir() -> Path:
    """Temporary folder, removed at the end: nothing piles up in the archive."""
    path = Path(tempfile.mkdtemp(prefix="tk11-tests-"))
    atexit.register(shutil.rmtree, path, ignore_errors=True)
    return path


def last_dump(kind: str) -> Path:
    found = sorted(DUMPS.glob(f"tk11-{kind}-*.bin"))
    if not found:
        sys.exit(f"There is no dump tk11-{kind}-<date>.bin in {DUMPS}")
    return found[-1]


def directory(flash: bytes) -> tuple:
    """Address of the valid record of Fusion's directory (there must be one, and no other),
    and the sectors: the directory, then the 13 it lists."""
    found = [a for a in range(0x0B0000, 0x1FC000, 256) if flash[a:a + 8] == b"TUF4\x01\x00\x0d\x00"]
    assert len(found) == 1, f"{len(found)} valid records"
    return found[0], [found[0] // 4096, *struct.unpack_from("<13H", flash, found[0] + 8)]


def merged(sector: bytes) -> bytes:
    """A sector of VFOs or settings as the firmware reads it: 512 bytes of content, then the
    changes logged after it, see LogLoad() in App/driver/py25q16.c."""
    content, log = bytearray(sector[:0x200]), sector[0x200:]
    if log[:8] != b"LOG1" + zlib.crc32(content).to_bytes(4, "little"):
        return sector
    for at in range(16, len(log), 16):
        where, data, check = struct.unpack_from("<H12sH", log, at)
        to, length = where & 0xFFF, where >> 12
        if 0 < length <= 12 and to + length <= len(content) and check == binascii.crc_hqx(log[at:at + 14], 0):
            content[to:to + length] = data[:length]
    return bytes(content).ljust(len(sector), b"\xff")


def settled(flash: bytes) -> bytes:
    """The same settings without any log: a test can then read them, or change them, at their place."""
    flash = bytearray(flash)
    sectors = directory(flash)[1][10:12]
    sectors += [(0x159000 + n * 0xB000) // 4096 + index for n in range(1, 3) for index in (9, 10)]
    for start in (sector * 4096 for sector in sectors):
        flash[start:start + 4096] = merged(bytes(flash[start:start + 4096]))
    return bytes(flash)


def cleared(flash: bytes) -> bytes:
    """Nothing in the zones of Fusion but its settings, and the logo of the original firmware: the dump may
    come from a radio that has slots and apps, even in the zones of an earlier flash layout."""
    flash, kept = bytearray(flash), {sector * 4096 for sector in directory(flash)[1]}
    if flash[0x156000:0x157000] == last_dump("sector-156000").read_bytes():
        kept.add(0x156000)
    for start in (*range(0x0B3000, 0x0C5000, 4096), *range(0x0C9000, 0x1FC000, 4096)):
        if start not in kept:
            flash[start:start + 4096] = b"\xff" * 4096
    return bytes(flash)


def first_start(image: Path, work: Path) -> bytes:
    """The flash once this firmware has started on it, with the settings at their place, without a log."""
    build(work / "move", ["move.c"], ["driver/crc.c"])
    (work / "cleared.bin").write_bytes(cleared(image.read_bytes()))
    subprocess.run([work / "move", work / "cleared.bin", work / "started.bin"], check=True, stdout=subprocess.DEVNULL)
    return settled((work / "started.bin").read_bytes())


def compiled(preset: str = "Fusion") -> list:
    """How the last firmware was compiled: one command per file."""
    return json.loads((ROOT / f"build/{preset}/compile_commands.json").read_text())


def features(preset: str = "Fusion") -> list:
    """The options of that firmware."""
    return sorted(set(re.findall(r"-D(ENABLE_\w+)", compiled(preset)[0]["command"])))


def build(output: Path, sources: list, app: list, extra: list = (), without: list = (), preset: str = "Fusion") -> None:
    """For this computer. The overlay apps and multiboot need the whole firmware: see emulator.py."""
    without = [*without, "ENABLE_FEAT_F4HWN_OVERLAY_APPS", "ENABLE_FEAT_F4HWN_OVERLAY_BEAM", "ENABLE_FEAT_F4HWN_MULTIBOOT",
               "ENABLE_FEAT_F4HWN_FW_ASSETS", "ENABLE_FEAT_F4HWN_MULTIBOOT_HOT_CFG", "ENABLE_FEAT_F4HWN_MULTIBOOT_OVERLAY", "ENABLE_FEAT_F4HWN_CPY_CFG"]
    command = ["clang", "-O1", "-g", "-fsanitize=address,undefined", "-w", "-std=gnu11",
               "-DALERT_TOT=10", "-DSQL_TONE=550", "-DPRINTF_INCLUDE_CONFIG_H",
               *(f"-D{name}" for name in features(preset) if name not in without),
               *(f'-D{name}="{value}"' for name, value in STRINGS.items()),
               "-I", str(SOURCES / "stub"), "-I", str(APP), "-I", str(ROOT / "Core/Inc"), *extra,
               *(str(SOURCES / s) for s in sources), *(str(APP / s) for s in app), "-o", str(output)]
    subprocess.run(command, check=True)
