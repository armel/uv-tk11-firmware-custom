#!/usr/bin/env python3
"""Checks the flash layout: App/driver/flash_layout.h against the other files that repeat
its numbers, against the latest full dump, and against what the storage driver does.

    python3 tk11/archive/tests/test_layout.py                        (needs clang)
"""

import re
import subprocess
import sys

sys.dont_write_bytecode = True
from common import ROOT, build, directory, features, last_dump, work_dir

SECTOR = 0x1000
WORK = work_dir()
IMAGE = last_dump("flash")
DUMP = IMAGE.read_bytes()
BLANK = b"\xff" * SECTOR
LOGO = 0x156000

HEADER = (ROOT / "App/driver/flash_layout.h").read_text()
L = {name: int(value, 0) for name, value in re.findall(r"^#define LAYOUT_(\w+)\s+(0x[0-9A-F]+|\d+)u\b", HEADER, re.M)}


def zone(name: str) -> tuple:
    return L[name + "_BASE"], L[name + "_BASE"] + L[name + "_SIZE"]


def zone_size(name: str) -> tuple:
    return L[name + "_BASE"], L[name + "_SIZE"]


def slots() -> dict:
    return {f"slot {n}": (b, b + L["SLOT_SIZE"])
            for n, b in zip("M1234", range(L["SLOTS_BASE"], sum(zone_size("SLOTS")), L["SLOT_SIZE"]), strict=True)}


def configs() -> dict:
    return {f"config {n}": (b, b + L["CONFIG_SIZE"])
            for n, b in zip("M1234", range(L["CONFIGS_BASE"], sum(zone_size("CONFIGS")), L["CONFIG_SIZE"]), strict=True)}


def assets() -> dict:
    return {f"assets {n}": (b, b + L["ASSET_SIZE"])
            for n, b in zip("M1234", range(L["ASSETS_BASE"], sum(zone_size("ASSETS")), L["ASSET_SIZE"]), strict=True)}


RESERVED = {**assets(), **{n: zone(n) for n in ("WORKSPACE", "RXTX_LOG")}}      # not used yet
MULTIBOOT = {**slots(), **configs(), "MB_STATE": zone("MB_STATE")}
KEPT = {"bootloader": (0, 0x8000), **MULTIBOOT, **{n: zone(n) for n in ("PROGRAM", "DIRECTORY", "CALIBRATION", "STOCK", "STOCK_SOUND", "APRS_LOG", "APP_POOL", "APP_JOURNAL", "OTHERS")}}


def no_overlap() -> str:
    zones = sorted((start, end, name) for name, (start, end) in {**RESERVED, **KEPT}.items())
    for start, end, name in zones:
        assert start % SECTOR == end % SECTOR == 0 and start < end <= L["FLASH_SIZE"], name
    for (_, end, a), (start, _, b) in zip(zones, zones[1:]):
        assert end <= start, f"{a} and {b} overlap"
    used = [z for z in zones if z[0] >= L["DIRECTORY_BASE"]]
    for (_, end, a), (start, _, b) in zip(used, used[1:]):
        assert end == start, f"unused room between {a} and {b}"
    return f"{len(zones)} zones, no unused room from {used[0][0]:#08x} up"


def in_one_piece() -> str:
    """Slots M, 1, 2, 3, 4, then configs M, 1, 2, 3, 4, then the apps, without any hole."""
    found = []
    for zones in (slots(), configs(), assets()):
        spans = list(zones.values())
        assert len(spans) == 5 and all(a[1] == b[0] for a, b in zip(spans, spans[1:])), zones
        found.append(f"{spans[0][0]:#08x}-{spans[-1][1] - 1:#08x}")
    pool = zone("APP_POOL")
    assert slots()["slot 4"][1] == configs()["config M"][0] and configs()["config 4"][1] == pool[0]
    assert pool[1] == zone("APP_JOURNAL")[0] and zone("APP_JOURNAL")[1] == zone("OTHERS")[0]
    assert slots()["slot 4"][0] <= LOGO < slots()["slot 4"][1], "the comments say that the logo is in slot 4"
    return "slots {}, configs {}, assets {}, ".format(*found) + f"{(pool[1] - pool[0]) // SECTOR} app pages from {pool[0]:#08x}"


def survives_updates() -> str:
    """The bootloader erases the program area: only the program may be in it."""
    inside = [n for n, (start, _) in {**RESERVED, **MULTIBOOT}.items() if start < L["PROGRAM_AREA_END"]]
    assert not inside, inside
    boot = DUMP[:0x8000]
    # movs r1, #0x78000 then r0, #0x8000, then the call that erases
    at = boot.find(bytes.fromhex("4ff4f021 4ff40040"))
    assert at > 0 and boot.count(bytes.fromhex("4ff4f021")) == 1, "erase call not found in the bootloader"
    assert 0x8000 + 0x78000 == L["PROGRAM_AREA_END"]
    return f"bootloader: erase(0x008000, 0x078000) at {at:#x}"


def same_program_limit() -> str:
    linker = re.search(r"FLASH \(rx\)\s*: ORIGIN = (0x\w+), LENGTH = (\d+)K", (ROOT / "Core/ap8048.ld").read_text())
    check = re.search(r"^FLASH_SIZE = (\d+) \* 1024", (ROOT / "cmake/check_image.py").read_text(), re.M)
    script = re.search(r"^FLASH_LIMIT=\$\(\((\d+) \* 1024\)\)", (ROOT / "compile-firmware.sh").read_text(), re.M)
    assert int(linker[1], 0) == L["PROGRAM_BASE"]
    assert int(linker[2]) == int(check[1]) == int(script[1]) == L["PROGRAM_SIZE"] // 1024
    image = (ROOT / "build/Fusion/f4hwn.fusion.bin").stat().st_size
    assert image <= L["PROGRAM_SIZE"]
    return f"{linker[2]} KB, image of {image} bytes"


def tool_agrees() -> str:
    """memory_map.py lists every zone, without a hole."""
    text = re.search(r"^AREAS = \((.*?)^\)", (ROOT / "tk11/tools/memory_map.py").read_text(), re.S | re.M)[1]
    areas = [(int(a, 0), int(b, 0), n) for a, b, n in re.findall(r"\((0x\w+), (0x\w+), \"(.*?)\"\)", text)]
    assert areas[0][0] == 0 and areas[-1][1] == L["FLASH_SIZE"]
    assert all(a[1] == b[0] for a, b in zip(areas, areas[1:])), "hole or overlap"
    for name, (start, end) in RESERVED.items():
        area = next(a for a in areas if a[0] <= start < a[1])
        assert end <= area[1] and area[2].startswith("reserved"), name
    covered = sum(b - a for a, b, n in areas if n.startswith("reserved"))
    assert covered == sum(b - a for a, b in RESERVED.values()), "reserved in the tool only"
    return f"{covered // 1024} KB reserved"


def page_agrees() -> str:
    """Same zones, same limits, same image size, in tk11/docs/tk11-memory.html."""
    page = (ROOT / "tk11/docs/tk11-memory.html").read_text()
    image = (ROOT / "build/Fusion/f4hwn.fusion.bin").stat().st_size
    told, options = int(re.search(r"^const FIRMWARE_BYTES = (\d+);", page, re.M)[1]), features()
    # The page gives the size with the FM radio and the spectrum, which may be off in this image
    full = "ENABLE_FMRADIO" in options and "ENABLE_SPECTRUM" in options
    assert told == image if full else told > image, f"the image has {image} bytes"
    text = re.search(r"^const LAYOUT = \[(.*?)^\];", page, re.S | re.M)[1]
    zones = [(int(a, 0), int(b, 0), kind) for a, b, kind in re.findall(r"\[(0x\w+), (0x\w+), \"(\w+)\"", text)]
    assert zones[0][0] == 0 and zones[-1][1] == L["FLASH_SIZE"]
    assert all(a[1] == b[0] for a, b in zip(zones, zones[1:])), "hole or overlap"
    plan = sorted((a, b) for a, b, kind in zones if kind == "plan")
    want = sorted(RESERVED.values())
    assert plan == want, f"{[hex(a) for a, _ in plan]} instead of {[hex(a) for a, _ in want]}"
    return f"{len(zones)} zones"


def radio_is_ready() -> str:
    """On the radio of the dump, the zones are blank, except the logo, erased since, the settings
    where an earlier build put them, which move at the next start, and what multiboot wrote."""
    ours = [s * SECTOR for s in directory(DUMP)[1]]
    if b"FMP4" in (DUMP[zone("MB_STATE")[0]:][:4], DUMP[zone("MB_STATE")[0] + SECTOR:][:4]):
        ours += [s for start, end in MULTIBOOT.values() for s in range(start, end, SECTOR)]
    zones = {**RESERVED, **MULTIBOOT}.values()
    used = [s for start, end in zones for s in range(start, end, SECTOR) if DUMP[s:s + SECTOR] != BLANK]
    settings = [s for s in used if s in ours]
    used = [s for s in used if s not in ours]
    assert used in ([], [LOGO]), [hex(s) for s in used]
    return f"{sum(b - a for a, b in zones) // 1024} KB, " + ("the logo is still in this dump" if used else "all blank") + ", settings to move" * bool(settings)


def places() -> list:
    config, shared = configs()["config M"][0] // SECTOR, zone("CALIBRATION")[0] // SECTOR
    return [zone("DIRECTORY")[0] // SECTOR, *range(config, config + 11), shared, shared + 1]


def settings_move() -> str:
    """The settings on the radio go to their place, and nothing else changes."""
    cuts = subprocess.run([WORK / "move", IMAGE, WORK / "after.bin"], capture_output=True, text=True)
    assert cuts.returncode == 0, cuts.stdout + cuts.stderr
    after = (WORK / "after.bin").read_bytes()
    old, new = directory(DUMP)[1], directory(after)[1]
    assert new == places(), new
    want = bytearray(DUMP)
    for s in old[1:]:
        want[s * SECTOR:(s + 1) * SECTOR] = BLANK
    for a, b in zip(old[1:], new[1:]):
        want[b * SECTOR:(b + 1) * SECTOR] = DUMP[a * SECTOR:(a + 1) * SECTOR]
    want[old[0] * SECTOR:(old[0] + 1) * SECTOR] = after[old[0] * SECTOR:(old[0] + 1) * SECTOR]
    assert after == want, [hex(s) for s in range(512) if after[s * SECTOR:(s + 1) * SECTOR] != want[s * SECTOR:(s + 1) * SECTOR]]
    return f"config M from {old[1] * SECTOR:#08x} to {new[1] * SECTOR:#08x}, {cuts.stdout.strip()}"


def moves_are_safe() -> str:
    """Settings anywhere, places taken, power cuts, writes that fail: nothing is lost."""
    runs = [subprocess.Popen([WORK / "move", "-", str(seed), "2000"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            for seed in range(1, 5)]
    outputs = [run.communicate()[0].strip() for run in runs]
    assert all(run.returncode == 0 for run in runs), "\n".join(outputs)
    cuts = sum(int(re.search(r"(\d+) power cuts", o)[1]) for o in outputs)
    assert cuts > 2000, "the cases that matter were hardly tried"
    return f"8000 made-up radios, {cuts} power cuts"


def blank_radio() -> str:
    """First start on a radio without any data of Fusion: everything at its place."""
    image = bytearray(DUMP)
    for s in directory(DUMP)[1]:
        image[s * SECTOR:(s + 1) * SECTOR] = BLANK
    (WORK / "new.bin").write_bytes(image)
    got = subprocess.run([WORK / "alloc", WORK / "new.bin"], capture_output=True, text=True, check=True).stdout.strip()
    assert got == "persistent=1 first=1 sectors=" + " ".join(f"{s:03x}" for s in places()), got
    return f"config M at {places()[1] * SECTOR:#08x}"


def allocation() -> str:
    runs = [subprocess.Popen([WORK / "alloc", "-", str(seed), "300"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            for seed in range(1, 5)]
    outputs = [run.communicate()[0].strip() for run in runs]
    assert all(run.returncode == 0 for run in runs), "\n".join(outputs)
    full, spilled = (sum(int(re.search(p, o)[1]) for o in outputs) for p in (r"(\d+) without", r"(\d+) that"))
    assert full > 50 and spilled > 50, "the cases that matter were hardly tried"
    return f"1200 random flashes, {spilled} of them took app pages, {full} had no room"


TESTS = {
    "zones do not overlap, nothing is wasted": no_overlap,
    "slots, configs, then apps, without a hole": in_one_piece,
    "updates only erase what can be lost": survives_updates,
    "same program limit everywhere": same_program_limit,
    "memory_map.py agrees": tool_agrees,
    "the page agrees": page_agrees,
    "the zones are free on the radio": radio_is_ready,
    "current settings go to their place": settings_move,
    "a move never loses anything": moves_are_safe,
    "new radio: settings at their place": blank_radio,
    "places already taken: app pages instead": allocation,
}

if __name__ == "__main__":
    build(WORK / "alloc", ["alloc.c"], ["driver/crc.c"])
    build(WORK / "move", ["move.c"], ["driver/crc.c"])
    failed = 0
    for name, test in TESTS.items():
        try:
            print(f"ok   {name}: {test()}")
        except Exception as error:
            failed += 1
            print(f"FAIL {name}: {type(error).__name__} {error}")
    print(f"{failed} FAILED" if failed else "ALL GOOD", f"({len(TESTS)} tests)")
    sys.exit(bool(failed))
