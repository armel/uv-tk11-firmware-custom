#!/usr/bin/env python3
"""Checks the encryption of the 5.x programs with the official firmware 5.00.19.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_code_key.py
"""

import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.dont_write_bytecode = True
sys.path[:0] = [str(ROOT / "tk11/tools"), str(ROOT / "tk11/flash")]
import code_key
from check_image import check
import flash

OFFICIAL = ROOT / "tk11/archive/firmware/tk11_v5.00.19_eng.bin"
FUSION = ROOT / "build/Fusion/f4hwn.fusion.bin"


def official():
    data = flash.official(OFFICIAL.read_bytes())
    plain = code_key.decrypt(data)
    assert code_key.kind(data) == "encrypted" and struct.unpack_from("<2I", plain) == (0x20001000, 0x81D9)
    assert plain[0x9C:0xA0] == struct.pack("<I", 0xB0BEBDC9)
    assert len(re.findall(rb"[ -~]{6,}", plain)) == 1415
    assert code_key.encrypt(plain) == data


def not_official():
    file = OFFICIAL.read_bytes()
    assert flash.official(file[:-8]) is None and flash.official(file[:0x400] + bytes(8) + file[0x408:]) is None
    assert flash.official(FUSION.read_bytes()) is None


def fusion():
    with tempfile.TemporaryDirectory() as folder:
        copy = Path(shutil.copy(FUSION, folder))
        subprocess.run([sys.executable, "-B", ROOT / "tk11/tools/code_key.py", copy], check=True, stdout=subprocess.DEVNULL)
        encrypted, plain = copy.with_suffix(".boot5.bin").read_bytes(), FUSION.read_bytes()
    assert len(encrypted) % 256 == 0 and check(encrypted)
    back = code_key.decrypt(encrypted)
    assert back[:len(plain)] == plain and set(back[len(plain):]) <= {0xFF}


def refusals():
    for data in (bytes(5), bytes(code_key.END - code_key.BASE + 4)):
        try:
            code_key.encrypt(data)
        except ValueError:
            continue
        raise AssertionError(f"{len(data)} bytes accepted")
    with tempfile.NamedTemporaryFile(suffix=".bin") as file:
        file.write(code_key.encrypt(FUSION.read_bytes()))
        file.flush()
        tool = subprocess.run([sys.executable, "-B", ROOT / "tk11/tools/code_key.py", file.name], capture_output=True)
        assert tool.returncode == 1 and not Path(file.name).with_suffix(".boot5.bin").exists()


if __name__ == "__main__":
    for test in (official, not_official, fusion, refusals):
        test()
        print("ok  ", test.__name__.replace("_", " "))
    print("ALL GOOD (4 tests)")
