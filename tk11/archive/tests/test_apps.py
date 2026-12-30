#!/usr/bin/env python3
"""Overlay apps on a simulated TK11 (sources/radio.c): the whole firmware and the local apps
run in the ARM emulator of Docker. tk11/tools/install_app.py installs them through
a simulated cable; then the radio is switched on, and keys are pressed.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_apps.py [FOLDER]    pictures of the screens go to FOLDER

Run ./compile-app.sh first. Optionally build ./compile-app.sh fm for the FM test."""

import re
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
import emulator
from common import APP, ROOT, features, first_start, last_dump, work_dir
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
    if script.parent.name != "fm" or path.exists():
        apps.append(path)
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
    check("nothing installed yet", done.returncode == 0 and "0 apps, 384 KB free of 384" in done.stdout, done.stdout + done.stderr)
    done = install(cable, APPS / "Snake.app", APPS / "Tetris.app", APPS / "BadApple.app")
    check("three apps installed", done.returncode == 0 and "3 apps, 180 KB free" in done.stdout, done.stdout[-300:] + done.stderr)
    done = install(cable, APPS / "Snake.app")
    check("same app again: updated, no more room taken", "Updated: Snake" in done.stdout and "3 apps, 180 KB free" in done.stdout, done.stdout[-300:])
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
    check("app removed, all its room is back", done.returncode == 0 and "2 apps, 368 KB free" in done.stdout, done.stdout[-300:] + done.stderr)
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
    for page in (0, 3, 95):
        foreign[POOL + page * PAGE + 100] = 0
    after, done = installed(bytes(foreign), APPS / "Snake.app", APPS / "Tetris.app")
    check("pages that are not ours are left alone", done.returncode == 0 and "3 pages hold data that is not ours" in done.stdout
          and changed(bytes(foreign), after) == {POOL + p * PAGE for p in (1, 2, 93, 94)}, done.stdout[-300:] + done.stderr)


def fm_radio() -> None:
    """Broadcast FM only runs when this firmware was compiled with the FM radio."""
    if not (APPS / "BroadcastFM.app").exists():
        print("Skipped: ./compile-app.sh fm for the optional FM test")
        return
    after, done = installed(BASE, APPS / "BroadcastFM.app", name="fm-capability")
    if FM:
        check("Broadcast FM installed", done.returncode == 0, done.stderr)
    else:
        check("Broadcast FM refused without the FM radio, and nothing is left of it", done.returncode == 1
              and "needs the FM radio" in done.stderr and not changed(BASE, after), done.stderr)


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


def one_by_one(path: Path):
    flash, done = installed(BASE, path)
    if done.returncode:
        return path.stem, None, done.stdout[-200:] + done.stderr
    keys = [(MENU_AT, "shot", "menu"), (5000, "key", "MENU"), (8900, "shot", "start"), (9500, "key", "MENU"), (10500, "key", "UP"), (11000, "key", "2"),
            (11500, "key", "DOWN"), (12000, "key", "STAR"), (13000, "shot", "later"), (14000, "key", "EXIT"), (15000, "key", "EXIT"),
            (16000, "key", "EXIT", 1500), (19000, "off")]
    run = play(flash, f"all-{path.stem}", keys)
    outside = {a for a in changed(flash, run.flash) if a < POOL}
    if run.shots["start"] == run.shots["menu"]:
        return path.stem, run, "comes back to the menu at once"
    return path.stem, run, "" if run.code == SWITCHED_OFF and not run.crashes and not outside else f"{run.log} {[hex(a) for a in outside]}"


OURS = {JOURNAL, *(POOL + p * PAGE for p in range(PAGES))}
shots = []
FLASH, _ = installed(BASE, APPS / "Snake.app", APPS / "Tetris.app")
MAIN = Run(WORK, FLASH, [(4500, "shot", "main"), (5000, "off")], name="plain").shots["main"]
with ThreadPoolExecutor(8) as threads:
    groups = [threads.submit(group) for group in (installation, noise, late_answers, foreign_pages, fm_radio, games, resume, crashes, power_cuts)]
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
