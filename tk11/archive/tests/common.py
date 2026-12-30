"""What the tests share: paths, options of the firmware, compilation."""

import json
import atexit
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
APP = ROOT / "App"
SOURCES = Path(__file__).resolve().parent / "sources"
DUMPS = ROOT / "tk11/archive/dumps"

STRINGS = {"AUTHOR_STRING": "EGZUMER+F4HWN", "AUTHOR_STRING_1": "EGZUMER", "AUTHOR_STRING_2": "F4HWN",
           "BUILD_COMMIT": "nogit", "EDITION_STRING": "Fusion", "DISPLAY_VERSION_STRING_2": "v8.0.0",
           "VERSION_STRING": "v8.0.0", "VERSION_STRING_1": "v0.22", "VERSION_STRING_2": "v8.0.0"}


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


def first_start(image: Path, work: Path) -> bytes:
    """The flash once this firmware has started on it, with the settings at their place."""
    build(work / "move", ["move.c"], ["driver/crc.c"])
    subprocess.run([work / "move", image, work / "started.bin"], check=True, stdout=subprocess.DEVNULL)
    return (work / "started.bin").read_bytes()


def compiled(preset: str = "Fusion") -> list:
    """How the last firmware was compiled: one command per file."""
    return json.loads((ROOT / f"build/{preset}/compile_commands.json").read_text())


def features(preset: str = "Fusion") -> list:
    """The options of that firmware."""
    return sorted(set(re.findall(r"-D(ENABLE_\w+)", compiled(preset)[0]["command"])))


def build(output: Path, sources: list, app: list, extra: list = (), without: list = (), preset: str = "Fusion") -> None:
    """For this computer. The overlay apps and multiboot need the whole firmware: see emulator.py."""
    without = [*without, "ENABLE_FEAT_F4HWN_OVERLAY_APPS", "ENABLE_FEAT_F4HWN_OVERLAY_BEAM", "ENABLE_FEAT_F4HWN_MULTIBOOT",
               "ENABLE_FEAT_F4HWN_MULTIBOOT_HOT_CFG", "ENABLE_FEAT_F4HWN_MULTIBOOT_OVERLAY", "ENABLE_FEAT_F4HWN_CPY_CFG"]
    command = ["clang", "-O1", "-g", "-fsanitize=address,undefined", "-w", "-std=gnu11",
               "-DALERT_TOT=10", "-DSQL_TONE=550", "-DPRINTF_INCLUDE_CONFIG_H",
               *(f"-D{name}" for name in features(preset) if name not in without),
               *(f'-D{name}="{value}"' for name, value in STRINGS.items()),
               "-I", str(SOURCES / "stub"), "-I", str(APP), "-I", str(ROOT / "Core/Inc"), *extra,
               *(str(SOURCES / s) for s in sources), *(str(APP / s) for s in app), "-o", str(output)]
    subprocess.run(command, check=True)
