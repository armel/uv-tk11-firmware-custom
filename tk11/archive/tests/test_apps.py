#!/usr/bin/env python3
"""Overlay apps on a simulated TK11 (sources/radio.c): the whole firmware and the local apps
run in the ARM emulator of Docker. tk11/tools/install_app.py installs them through
a simulated cable; then the radio is switched on, and keys are pressed.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_apps.py [FOLDER]    pictures of the screens go to FOLDER

Run ./compile-app.sh first."""

import re
import struct
import subprocess
import sys
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
import emulator
from common import APP, ROOT, build, directory, features, first_start, last_dump, merged, work_dir
from emulator import POWER_CUT, RESTARTED, SWITCHED_OFF, Cable, Run, build_app, picture

sys.path.insert(0, str(ROOT / "tk11/tools"))
import install_app as tool

APPS = ROOT / "build" / "Apps"
POOL, PAGE, PAGES = tool.APP_POOL_BASE, 4096, tool.APP_POOL_PAGES
JOURNAL = POOL + PAGES * PAGE
WORK = work_dir()
OPEN_MENU = [(3500, "key", "F"), (3800, "key", "7")]
MENU_AT = 4500
results = []


def docker_image() -> bool:
    try:
        return bool(subprocess.run(["docker", "images", "-q", emulator.DOCKER], capture_output=True).stdout.strip())
    except FileNotFoundError:
        return False


def check(name: str, good: bool, detail: str = "") -> None:
    results.append(bool(good))
    print("ok  " if good else "FAIL", name, "" if good else detail, flush=True)


def install(cable: Cable, *args) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, "-B", ROOT / "tk11/tools/install_app.py", "-p", cable.port, *map(str, args)],
                          capture_output=True, text=True)


def installed(flash: bytes, *files, name=None) -> tuple:
    cable = Cable(WORK, flash, name=name or "+".join(Path(f).stem for f in files))
    done = install(cable, *files)
    return cable.unplug(), done


def changed(before: bytes, after: bytes) -> set:
    return {a for a in range(0, len(before), PAGE) if before[a:a + PAGE] != after[a:a + PAGE]}


def play(flash: bytes, name: str, events: list, **options) -> Run:
    return Run(WORK, flash, OPEN_MENU + events, name=name, **options)


CRASH = """#include "app_api.h"
__attribute__((used)) void app_main(const app_api_t *api) {
    %s
    *(volatile unsigned *)0x50000410 = 1;
}
"""
ACCEPTS_KEY = "while (api->get_key() == 19) api->delay_ms(10);"
STACK = """#include "app_api.h"
__attribute__((naked, used)) void app_main(const app_api_t *api) {
    __asm("ldr r0, =0x1000\\n mov sp, r0\\n push {r0}\\n b .\\n");
}
"""

# Ignore older files and the diagnostic apps that also live in build/Apps.
apps = []
for script in sorted((APP / "apps").glob("*/build.sh")):
    name = re.search(r'^APP_NAME="([^"]+)"', script.read_text(), re.M)[1]
    path = APPS / (name.replace(" ", "") + ".app")
    apps.append(path)
build(WORK / "fm-test", ["fm.c"], [])
subprocess.run([WORK / "fm-test"], check=True)
if not docker_image() or not any(path.exists() for path in apps):
    print("Skipped: needs Docker with the image", emulator.DOCKER, "and ./compile-app.sh")
    sys.exit(0)
FM = "ENABLE_FMRADIO" in features()
apps = [path for path in apps if not tool.File(path).needs & 1 or FM]
emulator.build(WORK)
# After a whole first start: with multiboot, the radio has made its slot M
BASE = Run(WORK, first_start(last_dump("flash"), WORK), [(5000, "off")], "first").flash



def installation() -> None:
    cable = Cable(WORK, BASE, name="install")
    done = install(cable)
    check("nothing installed yet", done.returncode == 0 and "0 apps, 516 KB free of 516" in done.stdout, done.stdout + done.stderr)
    done = install(cable, APPS / "Snake.app", APPS / "Tetris.app", APPS / "BadApple.app")
    check("three apps installed", done.returncode == 0 and "3 apps, 312 KB free" in done.stdout, done.stdout[-300:] + done.stderr)
    done = install(cable, APPS / "Snake.app")
    check("same app again: updated, no more room taken", "Updated: Snake" in done.stdout and "3 apps, 312 KB free" in done.stdout, done.stdout[-300:])
    done = install(cable, APPS / "APRS.app")
    check("APRS installed", done.returncode == 0 and "Installed: APRS" in done.stdout, done.stdout[-300:] + done.stderr)
    install(cable, "--remove", "APRS")
    # The installer refuses this name before uploading any code. A copy with
    # just the name changed avoids importing an incompatible app for the test.
    blocked = WORK / "CWKeyer.app"
    image = bytearray((APPS / "Snake.app").read_bytes())
    image[20:36] = b"CW Keyer".ljust(16, b"\0")
    blocked.write_bytes(image)
    done = install(cable, blocked)
    check("app of the UV-K1's chip refused", done.returncode == 1 and "registers of the UV-K1's chip" in done.stderr, done.stderr)
    done = install(cable, "--remove", "Bad Apple")
    check("app removed, all its room is back", done.returncode == 0 and "2 apps, 500 KB free" in done.stdout, done.stdout[-300:] + done.stderr)
    touched = changed(BASE, cable.unplug())
    check("only 4 pages of the pool changed", len(touched) == 4 and all(POOL <= a < JOURNAL for a in touched), str([hex(a) for a in touched]))


def noise() -> None:
    cable = Cable(WORK, BASE, name="noise", noise=1500)
    for _ in range(3):
        done = install(cable, APPS / "Snake.app", APPS / "Tetris.app")
        if done.returncode == 0:
            break
    check("noisy cable: same content", changed(FLASH, cable.unplug()) == set(), done.stdout[-200:] + done.stderr)


def late_answers() -> None:
    """The tool gives up waiting, asks again, then gets both answers."""
    for late in (60, 70, 80):
        cable = Cable(WORK, BASE, name=f"late{late}", late=late)
        done = install(cable, APPS / "Snake.app", APPS / "Tetris.app")
        check(f"one answer in {late} comes too late: same content", done.returncode == 0 and changed(FLASH, cable.unplug()) == set(),
              done.stdout[-200:] + done.stderr)


def foreign_pages() -> None:
    foreign = bytearray(BASE)
    for page in (0, 3, PAGES - 1):
        foreign[POOL + page * PAGE + 100] = 0
    after, done = installed(bytes(foreign), APPS / "Snake.app", APPS / "Tetris.app")
    check("pages that are not ours are left alone", done.returncode == 0 and "3 pages hold data that is not ours" in done.stdout
          and changed(bytes(foreign), after) == {POOL + p * PAGE for p in (1, 2, PAGES - 3, PAGES - 2)}, done.stdout[-300:] + done.stderr)
    # The radio only looks for apps in the first pages: the others cannot hold a header
    foreign = bytearray(BASE)
    for page in range(tool.APP_SLOT_COUNT):
        foreign[POOL + page * PAGE + 100] = 0
    after, done = installed(bytes(foreign), APPS / "Snake.app", name="no-header-page")
    check("no page left for a header: refused", done.returncode == 1 and "no room for Snake" in done.stderr
          and not changed(bytes(foreign), after), done.stdout[-300:] + done.stderr)


def fm_radio() -> None:
    """Broadcast FM only runs when this firmware was compiled with the FM radio."""
    after, done = installed(BASE, APPS / "BroadcastFM.app", name="fm-capability")
    if FM:
        check("Broadcast FM installed", done.returncode == 0, done.stderr)
        if "ENABLE_FMRADIO_EMBEDDED" not in features():
            keys = [(3500, "key", "F"), (3800, "key", "0")]
            digits = [(5500 + i * 350, "key", digit) for i, digit in enumerate("975")]
            run = Run(WORK, after, [*keys, *digits, (7000, "shot", "fm"), (7300, "key", "EXIT"), (8500, "off")], "fm-save")
            at = directory(run.flash)[1][11] * PAGE
            freq = struct.unpack_from("<H", merged(run.flash[at:at + PAGE]), 0x20)[0]
            again = Run(WORK, run.flash, [*keys, (7000, "shot", "fm"), (7300, "off")], "fm-load")
            check("Broadcast FM remembers 97.5 MHz across restarts", freq == 975 and run.shots == again.shots, str(freq))
    else:
        check("Broadcast FM refused without the FM radio, and nothing is left of it", done.returncode == 1
              and "needs the FM radio" in done.stderr and not changed(BASE, after), done.stderr)


def shortcuts() -> None:
    """Read the slot actually launched from the journal, including after relocation."""
    targets = {"5": "Spectrum"}
    if FM and "ENABLE_FMRADIO_EMBEDDED" not in features():
        targets["0"] = "BroadcastFM"
    if "ENABLE_SPECTRUM" in features():
        del targets["5"]
    if not targets:
        return
    files = [APPS / (app + ".app") for app in targets.values()]
    for label, flash in (("absent", FLASH), ("first", installed(BASE, *files, name="first-slots")[0]),
                         ("moved", installed(FLASH, *reversed(files), name="other-slots")[0])):
        for key, app in targets.items():
            header = tool.File(APPS / (app + ".app")).header[:36]
            slots = [slot for slot in range(PAGES) if flash[POOL + slot * PAGE:POOL + slot * PAGE + 36] == header]
            for long_press in ([False, True] if key == "0" else [False]):
                shortcut = "long-0" if long_press else "F+" + key
                keys = [(3500, "key", "0", 1200)] if long_press else [(3500, "key", "F"), (3800, "key", key)]
                run = Run(WORK, flash, [*keys, (6200, "key", "EXIT"), (7500, "off")], f"{label}-{shortcut}")
                slot = run.flash[JOURNAL + 4]
                ok = slot == 255 and not slots if label == "absent" else slots == [slot]
                check(f"{shortcut} / {app} ({label})", ok and not run.crashes and run.code == SWITCHED_OFF,
                      f"slots={slots}, launched={slot} {run.log}")


def spectrum_conversion() -> None:
    if "ENABLE_SPECTRUM" in features():
        return
    flash, done = installed(BASE, APPS / "Spectrum.app", name="install-sweep")
    keys = [(3300 + i * 400, "key", digit) for i, digit in enumerate("650000")]
    run = Run(WORK, flash, [*keys, (6800, "key", "F"), (7100, "key", "5"), (9000, "off")], "sweep", BUS="1")
    # REG_39 is the upper word of RX0. The whole sweep should stay near 150 MHz.
    high = [int(word) for t, word in re.findall(r"bus: (\d+) ms, chip 0 57=(\d+)", run.log) if int(t) > 7500]
    check("Spectrum at 650 MHz sweeps the IF", not done.returncode and not run.crashes and len(high) > 10
          and all(14000000 < word << 16 < 16000000 for word in high), str(high[:10]))


def games() -> None:
    run = play(FLASH, "snake", [(MENU_AT, "shot", "menu"), (5000, "key", "MENU"), (6500, "shot", "title"), (7000, "key", "MENU"),
                                (9000, "shot", "game"), (10000, "key", "EXIT"), (11000, "shot", "back"), (11500, "off")])
    shots[0:0] = run.shots.values()
    check("Snake runs, EXIT comes back to the menu", run.code == SWITCHED_OFF and run.crashes == 0 and run.shots["back"] == run.shots["menu"]
          and len(set(run.shots.values())) == 3, run.log)
    check("it only wrote its page and the journal", changed(FLASH, run.flash) <= OURS, run.log)
    run = play(FLASH, "tetris", [(MENU_AT, "key", "DOWN"), (5000, "key", "MENU"), (7000, "shot", "title"), (7500, "key", "MENU"),
                                 (12000, "shot", "game"), (13000, "key", "EXIT"), (14000, "off")])
    shots.extend(run.shots.values())
    check("Tetris runs", run.code == SWITCHED_OFF and run.crashes == 0, run.log)


def resume() -> None:
    run = play(FLASH, "off", [(5000, "key", "MENU"), (6500, "shot", "title"), (7000, "off")])
    again = Run(WORK, run.flash, [(4500, "shot", "resumed"), (6000, "key", "EXIT"), (7000, "off")], name="again")
    check("switched off in Snake: comes back to it", again.shots["resumed"] == run.shots["title"], again.log)
    third = Run(WORK, again.flash, [(4500, "shot", "main"), (5000, "off")], name="third")
    check("left with EXIT: the next start is normal", third.shots["main"] == MAIN, third.log)
    held = Run(WORK, run.flash, [(0, "key", "EXIT", 1500), (6000, "shot", "main"), (6500, "off")], name="held")
    check("a key held at power on skips the app", held.shots["main"] == MAIN, held.log)


def crashes() -> None:
    faulty = [build_app(WORK, "Early", CRASH % ""), build_app(WORK, "Late", CRASH % ACCEPTS_KEY), build_app(WORK, "Stack", STACK)]
    flash, done = installed(BASE, *faulty)
    check("three faulty apps installed", "3 apps" in done.stdout, done.stdout + done.stderr)
    for number, (name, keys) in enumerate((("Early", []), ("Late", [(6500, "key", "5")]), ("Stack", []))):
        down = [(MENU_AT + 300 * i, "key", "DOWN") for i in range(number)]
        run = play(flash, name, [*down, (5600, "key", "MENU"), *keys, (8000, "shot", "error"), (9000, "key", "EXIT"), (12000, "off")])
        shots.extend(run.shots.values())
        after = Run(WORK, run.flash, [(4500, "shot", "main"), (5000, "off")], name=f"{name}-after")
        check(f"{name}: the crash is shown, then the radio restarts normally", run.code == RESTARTED and run.crashes == 1 and after.crashes == 0
              and after.shots["main"] == MAIN, run.log + after.log)


def power_cuts() -> None:
    """At each change of the flash during a game, up to the last one."""
    def one(cut: int):
        run = play(FLASH, f"cut{cut}", [(5000, "key", "MENU"), (7000, "key", "MENU"), (9000, "key", "EXIT"), (11000, "off")], CUT=cut)
        if run.code != POWER_CUT:
            return None
        after = Run(WORK, run.flash, [(4500, "key", "EXIT"), (5500, "key", "EXIT"), (6500, "key", "F"), (6800, "key", "7"),
                                      (7500, "key", "MENU"), (9500, "shot", "title"), (10000, "off")], name=f"cut{cut}-after")
        good = not after.crashes and after.code == SWITCHED_OFF and changed(FLASH, after.flash) <= OURS
        return "" if good else f"cut {cut}: {after.log}"
    cuts = [one(cut) for cut in range(1, 7)]
    check(f"{sum(c is not None for c in cuts)} power cuts: the radio always starts, its settings are intact",
          cuts[0] is not None and cuts[-1] is None and not any(cuts), str(cuts))


def flashmap() -> None:
    """Only the final dumps should change when the last byte of the TK11 changes."""
    app = APPS / "FlashMap.app"
    flash, done = installed(BASE, app, name="map-install")
    check("FlashMap requires read access to TK11 layout 2", done.returncode == 0 and
          tool.File(app).needs == 0xC0000000, done.stderr)
    events = [(4300, "key", "MENU"), (4800, "shot", "boot")]
    for i, key in enumerate("4567890"):
        at = 5000 + 500 * i
        events += [(at, "key", key), (at + 350, "shot", key)]
    events += [(8500, "key", "F"), (9000, "key", "DOWN"), (9500, "key", "MENU"), (9900, "shot", "first"),
               (10100, "key", "F"), (10600, "key", "DOWN"), (11000, "shot", "last"),
               (11300, "key", "STAR"), (11700, "shot", "text"), (12000, "key", "EXIT"),
               (12500, "key", "EXIT"), (13000, "off")]
    a, b = [play(flash[:-1] + x, f"map-{i}", events) for i, x in enumerate((b"A", b"B"))]
    check("FlashMap reads through 0x1fffff in hex and text", len(set(a.shots.values())) == 11 and
          {k for k in a.shots if a.shots[k] != b.shots[k]} == {"last", "text"}, a.log + b.log)
    check("only the launcher journal changes", all(changed(flash[:-1] + x, run.flash) <= {JOURNAL}
          for x, run in zip((b"A", b"B"), (a, b))))


def rflog() -> None:
    """Use the Radio menu and actual monitor and PTT keys on a simulated TK11."""
    start, end = 0x0B5000, 0x0BD000
    flash, done = installed(BASE, APPS / "RFLog.app", name="log-install")
    check("RF Log starts off", done.returncode == 0 and flash[start:end] == b"\xff" * (end - start), done.stderr)
    keys = ("MENU", "UP", "UP", "UP", "MENU", "UP", "MENU", "DOWN", "MENU", "EXIT", "EXIT")
    on = Run(WORK, flash, [(3500 + 400 * i, "key", k) for i, k in enumerate(keys)] + [(8800, "off")], "log-on")
    traffic = Run(WORK, on.flash, [(3500, "key", "SIDE1"), (5450, "key", "SIDE1"), (7000, "key", "PTT", 1800),
                                   (10100, "key", "F"), (10500, "key", "7"), (10900, "key", "MENU"),
                                   (11700, "shot", "all"), (12000, "key", "STAR"), (12400, "shot", "meter"),
                                   (12800, "key", "MENU"), (13200, "shot", "rx"), (13600, "key", "MENU"),
                                   (14000, "shot", "tx"), (14500, "key", "EXIT"), (15100, "off")], "log-rxtx")
    rows = [traffic.flash[a:a + 32] for a in range(start, start + 96, 32)]
    check("session marker, monitor RX and TX in config M", [r[12] for r in rows] == [8, 0x24, 0x21] and
          all(r[20:24] == b"RFL1" and r[-1] == 0xA5 for r in rows) and
          rows[1][:4] == rows[2][:4] != bytes(4) and changed(on.flash, traffic.flash) <= {start, JOURNAL},
          str([r.hex() for r in rows]))
    check("RF Log filters and meter", len(set(traffic.shots.values())) == 4, traffic.log)
    clear = [(4300, "key", "MENU"), (5000, "shot", "before"), (5500, "key", "MENU", 900), (6600, "shot", "ask"),
             (7000, "key", "MENU", 900), (8300, "shot", "after"), (8700, "key", "EXIT"), (9500, "off")]
    saved = play(traffic.flash, "log-clear", clear)
    check("RF Log survives a restart and clears on two long presses", len(set(saved.shots.values())) == 3 and
          saved.flash[start:end] == flash[start:end] and changed(traffic.flash, saved.flash) <= {start, JOURNAL}, saved.log)
    foreign = traffic.flash[:end - 4] + b"old!" + traffic.flash[end:]
    blocked = play(foreign, "log-busy", clear)
    check("foreign data even after blank rows prevents both logging and clearing", len(set(blocked.shots.values())) == 1
          and blocked.shots["before"] != saved.shots["after"] and changed(foreign, blocked.flash) <= {JOURNAL}, blocked.log)
    torn = traffic.flash[:start + 95] + b"\xff" + traffic.flash[start + 96:]
    after = Run(WORK, torn, [(4000, "off")], "log-interrupted").flash
    check("restart skips a record without its commit byte", after[start:start + 96] == torn[start:start + 96]
          and after[start + 108] == 8 and after[start + 127] == 0xA5)


def system_info() -> None:
    app = APPS / "SystemInfo.app"
    flash, done = installed(BASE, app, name="info-install")
    check("SystemInfo requires the TK11 services", done.returncode == 0 and
          tool.File(app).needs == 0xA0000000, done.stderr)
    events = [(4300, "key", "MENU"), (5000, "shot", "1")]
    for i in range(2, 9):
        at = 5300 + 500 * (i - 2)
        events += [(at, "key", str(i)), (at + 350, "shot", str(i))]
    events += [(9000, "key", "EXIT"), (9500, "off")]
    info = play(flash, "info-sections", events)
    check("eight SystemInfo sections, no changes outside the launcher journal",
          len(set(info.shots.values())) == 8 and changed(flash, info.flash) <= {JOURNAL}, info.log)

    # Give the first memory of config M a VHF frequency and scan list 1.
    memory = bytearray(flash)
    sectors = directory(flash)[1]
    struct.pack_into("<I12x", memory, sectors[1] * PAGE, 14550000)
    struct.pack_into("<H", memory, sectors[9] * PAGE, 0x0102)
    more = play(bytes(memory), "info-channel", events)
    check("SystemInfo reads channels from the active config", all(
        info.shots[k][128:] != more.shots[k][128:] for k in ("5", "6")), more.log)

    if "ENABLE_FEAT_F4HWN_QRCODE" not in features():
        return
    up = ["UP"] * (2 if "ENABLE_FEAT_F4HWN_SET_FNT" in features() else 1)
    keys = ["MENU", "DOWN", "DOWN", "DOWN", "DOWN", "MENU", *up, "MENU", "UP", "UP"]
    pages = []
    for i, key in enumerate(keys):
        at = 3500 + 400 * i
        pages.append((at, "key", key))
        if i >= len(keys) - 2:
            pages.append((at + 300, "shot", "wiki" if i == len(keys) - 2 else "code"))
    menu = Run(WORK, BASE, [*pages, (8500, "off")], "sysinf-menu")

    def qr(lcd, left, top):
        return bytes((lcd[y // 8 * 128 + x] >> (y % 8)) & 1
                     for y in range(top, top + 33) for x in range(left, left + 33))

    # Reference matrices decoded as github.com/armel/uv-tk11-firmware-custom and its /wiki.
    for label, page, crc in (("code", "7", 0x9C55CA87), ("wiki", "8", 0xE8E7A362)):
        matrix = qr(menu.shots[label], 72, 28)
        check(f"SysInf and SystemInfo show the TK11 {label} QR", zlib.crc32(matrix) == crc and
              matrix == qr(info.shots[page], 47, 24), menu.log)


def one_by_one(path: Path):
    flash, done = installed(BASE, path)
    if done.returncode:
        return path.stem, None, done.stdout[-200:] + done.stderr
    keys = [(MENU_AT, "shot", "menu"), (5000, "key", "MENU"), (8900, "shot", "start"), (9500, "key", "MENU"), (10500, "key", "UP"), (11000, "key", "2"),
            (11500, "key", "DOWN"), (12000, "key", "STAR"), (13000, "shot", "later"), (14000, "key", "EXIT"), (15000, "key", "EXIT"),
            (16000, "key", "EXIT", 1500), (19000, "off")]
    run = play(flash, f"all-{path.stem}", keys)
    outside = {a for a in changed(flash, run.flash) if a < POOL}
    if path.stem == "BroadcastFM":
        # Only the FM selection and 48 channels of the active settings sector.
        at = directory(flash)[1][11] * PAGE
        before, after = (merged(image[at:at + PAGE]) for image in (flash, run.flash))
        if before[:0x20] == after[:0x20] and before[0x88:] == after[0x88:]:
            outside.discard(at)
    if run.shots["start"] == run.shots["menu"]:
        return path.stem, run, "comes back to the menu at once"
    return path.stem, run, "" if run.code == SWITCHED_OFF and not run.crashes and not outside else f"{run.log} {[hex(a) for a in outside]}"


OURS = {JOURNAL, *(POOL + p * PAGE for p in range(PAGES))}
shots = []
FLASH, _ = installed(BASE, APPS / "Snake.app", APPS / "Tetris.app")
MAIN = Run(WORK, FLASH, [(4500, "shot", "main"), (5000, "off")], name="plain").shots["main"]
with ThreadPoolExecutor(8) as threads:
    groups = [threads.submit(group) for group in (installation, noise, late_answers, foreign_pages, fm_radio,
                                                  shortcuts, spectrum_conversion, games, resume, crashes, power_cuts,
                                                  flashmap, rflog, system_info)]
    done = list(threads.map(one_by_one, apps))
    for group in groups:
        group.result()
failed = [(name, problem) for name, _, problem in done if problem]
check(f"{len(done)} local apps open, take keys and leave without a crash", done and not failed, str(failed))

if len(sys.argv) > 1:
    folder = Path(sys.argv[1])
    picture(shots, folder / "apps-tests.png")
    picture([run.shots[k] for _, run, _ in done if run for k in ("start", "later") if k in run.shots], folder / "apps-all.png", 2, 8)
    print("\n".join(name for name, _, _ in done))
print("ALL GOOD" if all(results) else "SOME FAILED")
sys.exit(not all(results))
