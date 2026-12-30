#!/usr/bin/env python3
"""What the official firmware 5.00.19 asks of the radio chips to receive and to transmit.

Backs up what tk11/docs/tk11-transmit.md says. The functions of the official firmware run as they
are, in the ARM emulator of Docker, with the factory calibration of a dump: no radio is involved.

    tk11/flash/.venv/bin/python tk11/archive/analysis/factory_transmit.py tk11/archive/dumps/tk11-flash-<date>.bin [--log | --squelch] [MHz ...]

--log shows every write, instead of the table. --squelch shows the thresholds of each level instead,
as the official firmware computes them: RSSI, noise, glitch to open, then to close.
"""

import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.dont_write_bytecode = True
sys.path[:0] = [str(ROOT / "tk11/tools"), str(ROOT / "tk11/flash")]
import code_key
import flash

FIRMWARE = ROOT / "tk11/archive/firmware/tk11_v5.00.19_eng.bin"
DEFAULT = (1, 10, 20, 28.5, 50, 70, 120, 136, 145.5, 155, 173.9, 222, 262, 300, 375, 400, 433.5, 446, 469.9, 500, 700, 850, 1100)
# GPIO0 is bit 6 of REG_33, GPIO6 is bit 0. Nets of the schematic, from the notes of the CECHWN firmware
NETS = {"BK4829": ("430_RF1", "5T_EN", "5R_EN", "RF_5UC", "RF_5VC", "150_RF1", "CDCSS"),
        "BK4819N": ("50RC", "600RC", "RF_30EN", "800RC", "SW/MW", "150_RF2", "430_RF2")}


def nets(chip: str, value: int) -> str:
    return " ".join(name for n, name in enumerate(NETS[chip]) if value & (0x40 >> n)) or "-"


def run(dump: Path, frequencies: list, squelch: bool = False) -> str:
    with tempfile.TemporaryDirectory(prefix="tk11-transmit-") as folder:
        work = Path(folder)
        (work / "firmware").write_bytes(code_key.decrypt(flash.official(FIRMWARE.read_bytes())))
        (work / "flash").write_bytes(dump.read_bytes())
        source = Path(__file__).with_suffix(".c")
        (work / source.name).write_bytes(source.read_bytes())
        wanted = ("- " if squelch else "") + " ".join(str(round(f * 100000)) for f in frequencies)
        command = ("arm-none-eabi-gcc -mcpu=cortex-m3 -mthumb -Os -w -static -nostdlib -ffreestanding "
                   f"-fno-tree-loop-distribute-patterns -Wl,-Ttext-segment=0x10000000 {source.name} -lgcc -o run && timeout 60 ./run firmware flash {wanted}")
        return subprocess.run(["docker", "run", "--rm", "--init", "-v", f"{work}:/work", "-w", "/work", "uvk1-uvk5v3", "bash", "-c", command],
                              check=True, capture_output=True, text=True).stdout


def main() -> int:
    arguments = [a for a in sys.argv[1:] if a not in ("--log", "--squelch")]
    if not arguments:
        sys.exit(__doc__)
    text = run(Path(arguments[0]), [float(a) for a in arguments[1:]] or DEFAULT, "--squelch" in sys.argv)
    if "--log" in sys.argv or "--squelch" in sys.argv:
        print(text, end="")
        return 0
    for part in text.split("== frequency ")[1:]:
        print(f"{int(part.split()[0]) / 1e5:g} MHz")
        for name, block in re.findall(r"-- (.*)\n((?:(?!--).*\n)*)", part):
            last = {chip: int(value, 16) for chip, value in re.findall(r"(\w+) REG_33=(\w+)", block)}
            if name == "stop":
                continue
            print(f"  {name:15}", "; ".join(f"{chip} {value:04X} {nets(chip, value)}" for chip, value in last.items()))
        print("  power          ", ", ".join(f"{bias}" for bias in re.findall(r"bias (\d+)", part)), "gain", hex(int(re.search(r"gain (\d+)", part)[1])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
