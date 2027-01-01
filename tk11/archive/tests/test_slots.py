#!/usr/bin/env python3
"""tk11/tools/slots.py with the simulated radio of emulator.py at the end of a simulated cable.
The firmware that was compiled last goes into slot 1, then starts from there. Also: a radio that had
another flash layout, and the way out of it with tk11/tools/free_sector.py.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_slots.py    (needs Docker and clang)
"""

import re
import shutil
import signal
import struct
import subprocess
import sys
import time
import zlib
from concurrent.futures import ThreadPoolExecutor

sys.dont_write_bytecode = True
import test_multiboot as mb
from common import ROOT, VERSION, last_dump
from emulator import RESTARTED, Cable, build

WORK = mb.WORK
IMAGE = ROOT / "build/Fusion/f4hwn.fusion.bin"
PLAIN = IMAGE.read_bytes()


def tool(cable: Cable, *args) -> str:
    done = subprocess.run([sys.executable, "-B", ROOT / "tk11/tools/slots.py", "-p", cable.port, *map(str, args)],
                          capture_output=True, text=True)
    return f"exit {done.returncode}\n{done.stdout}{done.stderr}"


def session(radio: mb.Radio, name: str, *runs, **options) -> list:
    """The outputs of the tool, one per run, with the same radio. Its flash is kept."""
    if radio.boot5:
        options["CIPHER"] = "cipher"
    cable = Cable(WORK, radio.flash, name, **options)
    outputs = [tool(cable, *run) for run in runs]
    radio.flash = cable.unplug()
    assert cable.code == 0, cable.log
    return outputs


def expect(output: str, *parts) -> None:
    for part in parts:
        assert part in output, f"{part!r} is not in:\n{output}"


def whole_path(radio: mb.Radio) -> str:
    """Install, start, come back."""
    before = radio.flash = radio.adopted
    first, output, again = session(radio, f"path{radio.boot5}", (), ("--install", 1, IMAGE), ())
    expect(first, "exit 0", "✅ M  Fusion", "runs", "1  empty", "Config in use: M")
    expect(output, "exit 0", f"🎉 Slot 1: Fusion {VERSION}", f"✅ 1  Fusion           {VERSION}", "✅ M")
    expect(again, "exit 0", "✅ 1  Fusion")
    assert "comparing" not in output
    assert mb.changed(before, radio.flash) <= {"state", "slot 1", "config M"}, mb.changed(before, radio.flash)
    wanted = mb.put_slot(before, 1, PLAIN, b"Fusion")
    for start, end in ((0, 32), (48, mb.SLOT_SIZE)):        # the version is between the two
        assert radio.flash[mb.slot(1) + start:mb.slot(1) + end] == wanted[mb.slot(1) + start:mb.slot(1) + end]
    assert radio.choose(1).code == RESTARTED
    radio.on()
    radio.runs(PLAIN, 1)
    output, = session(radio, f"runs{radio.boot5}", ())
    expect(output, "Config in use: 1")
    assert re.search(r"✅ 1  Fusion.*runs", output) and not re.search(r"✅ M  Fusion.*runs", output), output
    assert radio.choose(0).code == RESTARTED
    radio.on()
    radio.runs(mb.FIRST, 0)
    return "the last build goes into slot 1, starts from it, then slot M comes back"


def bad_line(radio: mb.Radio) -> str:
    def one(name: str, **options) -> str:
        case = radio.copy(radio.adopted)
        output, = session(case, name, ("--install", 2, IMAGE), **options)
        expect(output, "exit 0", "🎉 Slot 2")
        assert case.flash[mb.slot(2) + 0x1000:][:len(PLAIN)] == PLAIN
        return name + (", repaired" if "comparing" in output else "")
    with ThreadPoolExecutor(2) as pool:
        done = [pool.submit(one, "noise", noise=4000), pool.submit(one, "late answers", late=150)]
        return "; ".join(result.result() for result in done)


def refused(radio: mb.Radio) -> str:
    logo = radio.adopted[:mb.LOGO] + b"original" + radio.adopted[mb.LOGO + 8:]
    case = radio.copy(logo)
    other = WORK / "other.bin"
    other.write_bytes(PLAIN.replace(b"F4HWN MULTIBOOT", b"F4HWN SOMETHING"))
    k1 = WORK / "k1.bin"
    k1.write_bytes(bytes.fromhex("00400020c1280008") + PLAIN[8:0x9C] + bytes(4) + PLAIN[0xA0:])
    outputs = session(case, "refused", ("--install", 2, IMAGE), ("--install", 0, IMAGE), ("--install", 1, other), ("--install", 1, k1))
    expect(outputs[0], "exit 1", "data that is not ours", "free_sector.py")
    expect(outputs[1], "exit 1", "slot M by itself")
    expect(outputs[2], "exit 1", "no multiboot", "--one-way")
    expect(outputs[3], "exit 1", "is neither an image for the TK11")
    assert mb.changed(logo, case.flash) <= {"config M"}
    outputs = session(case, "one-way", ("--install", 1, other, "--one-way", "--name", "Mine", "--firmware-version", "v9.8.7"))
    expect(outputs[0], "exit 0", "🎉 Slot 1: Mine v9.8.7")
    return "slot 2 with the original logo, slot M, a firmware without multiboot, one for the UV-K1"


def interrupted(radio: mb.Radio) -> str:
    """Ctrl-C half-way, on a slot that was full."""
    cable = Cable(WORK, radio.flash, "interrupted")
    running = subprocess.Popen([sys.executable, "-B", ROOT / "tk11/tools/slots.py", "-p", cable.port, "--install", "1", IMAGE],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                               # A test started in the background by a shell hands down a deaf ear to Ctrl-C
                               preexec_fn=lambda: signal.signal(signal.SIGINT, signal.SIG_DFL))
    while "10 %" not in running.stdout.readline():
        assert running.poll() is None
    running.send_signal(signal.SIGINT)
    _, error = running.communicate(timeout=20)
    expect(error, "Interrupted")
    time.sleep(0.2)
    expect(tool(cable), "exit 0", "1  empty", "✅ 2  Test")
    expect(tool(cable, "--install", 1, IMAGE), "exit 0", "✅ 1  Fusion")
    radio.flash = cable.unplug()
    assert radio.flash[mb.slot(1) + 0x1000:][:len(PLAIN)] == PLAIN
    return "the slot is empty for the radio; installing again works"


def empty_and_reset(radio: mb.Radio) -> str:
    radio.choose(1)
    radio.on()
    outputs = session(radio, "empty", ("--empty", 2), ("--reset-config", 1), ("--reset-config", 2))
    expect(outputs[0], "exit 0", "Slot 2 is empty", "2  empty")
    expect(outputs[1], "exit 1", "config 1 is in use")
    expect(outputs[2], "exit 0", "Config 2 is blank")
    assert set(radio.flash[mb.slot(2):mb.slot(3)]) == {255} == set(radio.flash[mb.config(2):mb.config(3)])
    radio.choose(0)
    radio.on()
    output, = session(radio, "reset", ("--reset-config", 1))
    expect(output, "exit 0", "Config 1 is blank")
    assert set(radio.flash[mb.config(1):mb.config(2)]) == {255}
    return "a slot, a config; not the config in use"


def new_flash() -> bytes:
    """What a radio holds before Fusion: the first full copy, without the sectors that Fusion had taken in it."""
    flash = bytearray(min((ROOT / "tk11/archive/dumps").glob("tk11-flash-*.bin")).read_bytes())
    flash[0x0B0000:0x0C0000] = b"\xff" * 0x10000
    return bytes(flash)


def new_radio(radio: mb.Radio) -> str:
    """Out of its box: Fusion comes over the cable, then two slots. Only the original logo needs to go."""
    flash = new_flash()
    used = {a for a in range(0x0B0000, 0x1FC000, mb.SECTOR) if set(flash[a:a + mb.SECTOR]) != {255}}
    assert used == {0x0C5000, 0x0C6000, 0x0C7000, 0x0C8000, mb.LOGO}, [hex(a) for a in used]
    case = radio.copy(mb.install(flash, mb.FIRST, radio.boot5))
    case.on()
    case.runs(mb.FIRST, 0)
    assert case.flash[mb.slot(0):mb.slot(1)] == radio.adopted[mb.slot(0):mb.slot(1)], "slot M"
    assert mb.directory(case.flash)[1][1] * mb.SECTOR == mb.config(0), "config M"
    one, two = session(case, f"new{radio.boot5}", ("--install", 1, IMAGE), ("--install", 2, IMAGE))
    expect(one, "exit 0", "🎉 Slot 1: Fusion")
    expect(two, "exit 1", "logo of the original firmware, in slot 2")
    freed = case.flash[:mb.LOGO] + b"\xff" * mb.SECTOR + case.flash[mb.LOGO + mb.SECTOR:]
    case.flash = freed          # what UV Studio does by itself, see uvstudio_bench.py
    two, = session(case, f"new{radio.boot5}-2", ("--install", 2, IMAGE))
    expect(two, "exit 0", "🎉 Slot 2: Fusion")
    for n in (1, 2):
        again = case.copy()
        assert again.choose(n).code == RESTARTED and mb.running(again.flash, radio.boot5, len(PLAIN)) == PLAIN, f"slot {n}"
    for a, b in ((0x080000, 0x0B0000), (0x0C5000, 0x0C9000), (0x1FC000, 0x200000)):
        assert case.flash[a:b] == flash[a:b], hex(a)
    return "slot M and config M are made, slot 1 needs nothing, slot 2 the place of the logo; both start"


CODE = bytes(range(256)) * 4
HEADER = struct.pack("<4sHBBIIHH16s16sIIHH", b"FAP1", 2, 1, 1, len(CODE), zlib.crc32(CODE), 0, 1, b"Earlier", b"1.0", 0x20000280, 0, 0, 0)


def app(first: int, page: int) -> tuple:
    """The header page of an app, and its code, in this page of a pool that starts at `first`."""
    code, header = CODE, HEADER
    pages = struct.pack("<BBH", 1, 0, page)
    return (first, header.ljust(0x64, b"\xff") + struct.pack("<H", zlib.crc32(pages) & 0xFFFF) + pages), (first + page * mb.SECTOR, code)


def other_layout(radio: mb.Radio) -> str:
    """5 slots of 112 KB, 5 configs, 96 app pages, and the logo of the original firmware: this firmware comes over
    the cable, then the zones are cleared."""
    logo = last_dump("sector-156000").read_bytes()
    flash = bytearray(mb.settings_at(mb.install(radio.before, mb.FIRST, radio.boot5), 0x164000))
    left = [(0x0B3000, b"FMP4" + bytes(24)), (0x0B6000, b"assets"), (0x0D1000, b"log"),
            *((0x0D3000 + n * 0x1D000 + at, b"FMB1 slot") for n in range(5) for at in (0, 0x1000, 0x12000)),
            (0x16F000 + 0xA160, b"v8.0.0"), *app(0x19B000, 95), (mb.LOGO, logo)]
    for at, data in left:
        assert set(flash[at:at + len(data)]) == {255}, hex(at)
        flash[at:at + len(data)] = data
    case, before = radio.copy(bytes(flash)), bytes(flash)
    case.on()
    case.runs(mb.FIRST, 0)
    # Nothing that is in the way is lost, and nothing takes it for its own. The sectors of config M whose
    # place is free go there, one by one: what they hold does not change
    assert mb.changed(before, case.flash) <= {"state", "config 1", "config M", "directory"}, mb.changed(before, case.flash)
    places = [[sector * mb.SECTOR for sector in mb.directory(image)[1]] for image in (before, case.flash)]
    for a in range(0x0B5000, len(before), mb.SECTOR):
        if set(before[a:a + mb.SECTOR]) != {255} and a not in places[0]:
            assert case.flash[a:a + mb.SECTOR] == before[a:a + mb.SECTOR], hex(a)
    for n in (*range(1, 10), 12, 13):       # all but the VFOs and the settings, which a start may write
        old, new = (image[place[n]:place[n] + mb.SECTOR] for image, place in zip((before, case.flash), places))
        assert old == new, f"sector {n} of the settings"
    assert places[1][1] == 0x164000 and mb.config(0) + mb.SECTOR in places[1], [hex(a) for a in places[1]]
    before = case.flash

    folder = WORK / "clear"
    shutil.copytree(ROOT / "tk11/tools", folder / "tk11/tools", ignore=shutil.ignore_patterns("__pycache__"))
    dumps = folder / "tk11/archive/dumps"
    dumps.mkdir(parents=True)
    cable = Cable(WORK, case.flash, "other-layout")

    def free(*args, answer: str = "", name: str = "free_sector") -> str:
        done = subprocess.run([sys.executable, "-B", f"tk11/tools/{name}.py", "-p", cable.port, *args], cwd=folder,
                              input=answer, capture_output=True, text=True)
        return f"exit {done.returncode}\n{done.stdout}{done.stderr}"

    # The map of the earlier app gives other pages now: nothing is erased through it
    again = folder / "Earlier.app"
    again.write_bytes(HEADER + CODE)
    for args in (("--remove", "Earlier"), (str(again),)):
        expect(free(*args, name="install_app"), "exit 1", "earlier flash layout", "Nothing was changed", "free_sector.py -p PORT --all")

    # The logo is named before the question, and saved in a file that --restore takes, even with --no-copy
    named = "START-UP LOGO OF THE ORIGINAL FIRMWARE, at 0x156000"
    expect(free("--all", answer="no\n").split("Type all")[0], "This includes the " + named)
    assert not [*dumps.iterdir()]
    expect(free("--all", answer="all\n"), "exit 0", "original logo included", "Original logo saved", "Cleared")
    expect(free("--all"), "exit 0", "Nothing is in the way")
    apart, = dumps.glob("tk11-sector-156000-*.bin")
    assert apart.read_bytes() == logo
    expect(free("0x156000", "--restore", str(apart), answer="156000\n"), "exit 0", "Restored")
    expect(free("--all", "--no-copy", answer="all\n"), "exit 0", "This is the " + named, apart.name, "Cleared")
    # Once cleared, the same app can be installed, replaced and removed
    for args, done in (((str(again),), "Installed: Earlier"), ((str(again),), "Updated: Earlier"), (("--remove", "Earlier"), "0 apps")):
        expect(free(*args, name="install_app"), "exit 0", done)
    case.flash = cable.unplug()
    settings = {sector * mb.SECTOR for sector in mb.directory(case.flash)[1]}
    zones = [a for a in (*range(0x0B5000, 0x0C5000, mb.SECTOR), *range(mb.slot(0), 0x1FB000, mb.SECTOR)) if a not in settings]
    assert all(set(case.flash[a:a + mb.SECTOR]) == {255} for a in zones)
    copy, = set(dumps.iterdir()) - {apart}
    first, saved = int(copy.name.split("-")[2], 16), copy.read_bytes()
    for a in zones:
        if set(before[a:a + mb.SECTOR]) != {255}:
            assert saved[a - first:a - first + mb.SECTOR] == before[a:a + mb.SECTOR], hex(a)

    case.on()
    case.runs(mb.FIRST, 0)
    assert case.flash[mb.slot(0):mb.slot(3)] == radio.adopted[mb.slot(0):mb.slot(3)]
    assert mb.directory(case.flash)[1][1] * mb.SECTOR == mb.config(0)
    return "nothing is erased on its own; once cleared, slot M is made and config M goes to its place"


def main() -> int:
    build(WORK)
    six, five = mb.prepare(False), mb.prepare(True)
    good = True

    def run(test, radio) -> tuple:
        case = radio.copy()
        case.adopted, case.before = radio.adopted, radio.before
        try:
            return True, test(case)
        except AssertionError as error:
            return False, f"FAILED line {error.__traceback__.tb_next.tb_lineno}: {error}"

    with ThreadPoolExecutor(6) as pool:
        tests = [(whole_path, six), (whole_path, five), (bad_line, six), (refused, six), (interrupted, six), (empty_and_reset, six), (other_layout, six),
                 (new_radio, six), (new_radio, five)]
        for (test, radio), result in zip(tests, [pool.submit(run, *each) for each in tests]):
            passed, text = result.result()
            good &= passed
            print(f"  {test.__name__:16} {'5.x' if radio.boot5 else '6.x'}  {text}", flush=True)
    print("ALL GOOD" if good else "FAILED")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
