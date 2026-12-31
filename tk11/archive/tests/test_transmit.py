#!/usr/bin/env python3
"""Transmitting (preset Fusion), on the simulated radio of emulator.py: a press on the PTT must send to the radio chips what the official firmware sends, whose real functions
run in the emulator, at its low, medium and high power, and only from 136 to 174 and from 400
to 470 MHz, where the menus F Lock and TXLock allow it. The preset Custom, which only receives, must send nothing of the kind.

    ./compile-firmware.sh Fusion && ./compile-firmware.sh Custom
    tk11/flash/.venv/bin/python tk11/archive/tests/test_transmit.py [PICTURE.png]      (needs Docker)

It says what the firmware asks of the chips, not what comes out of the antenna.
"""
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
import common
from common import APP, DUMPS, ROOT, directory, first_start, last_dump, work_dir
from emulator import Cable, Run, build, build_app, picture
sys.path.append(str(ROOT / "tk11/archive/analysis"))
import factory_transmit

PTT, HELD = 6500, 1500
F_LOCK, F_LOCK_CE, F_LOCK_ALL, F_LOCK_NONE = 0xA150, 3, 9, 10      # by default 137 to 174 and 400 to 470 MHz
TIME_OUT = 0xA002                   # 5 s each
CALIBRATION = {"136-174": 0xA02A0, "400-470": 0xA02D0}
ALLOWED = (137, 145.5, 146, 155, 173.9875, 400, 433.5, 435, 446, 469.9875)
CONVERTED = {580: 450, 600: 450, 630: 500, 650: 500, 680: 550, 700: 550, 730: 570, 750: 570}
REFUSED = (27, 50, 100, 120, 135.9875, 174, 174.0125, 222, 300, 350, 399.9875, 470, 470.0125, 500, *CONVERTED, 760, 800, 839, 868, 950)
AIR = {0x24: 0xFFFF, 0x30: 0xFFFF, 0x36: 0xFFFF, 0x37: 0xFFFF, 0x38: 0xFFFF, 0x39: 0xFFFF, 0x43: 0xFFFF, 0x47: 0xFFFF, 0x50: 0xFFFF,
       0x51: 0xFFFF, 0x52: 0xFFFF, 0x1F: 0xFFFF, 0x7D: 0xFFE0}      # the low bits of REG_7D are the gain of the microphone, a menu
LEVELS = ("LOW 5", "MID", "HIGH")   # of the menu Power: the low, medium and high power of the official firmware
LOWER = {145.5: ((64, 63), (74, 63), (81, 63), (91, 63)), 433.5: ((50, 0x00), (50, 0x02), (50, 0x04), (75, 63))}     # LOW 1 to LOW 4: % of its low power, gain
PUMP = 0xC65A                       # REG_1F, which the official firmware sets when it starts
good = True


def check(what: str, right, detail="") -> None:
    global good
    good &= bool(right)
    print("ok  " if right else "FAIL", what, "" if right else detail, flush=True)


def setting(flash: bytes, address: int, value: int) -> bytes:
    flash = common.settled(flash)
    at = directory(flash)[1][1 + address // 4096] * 4096 + address % 4096
    return flash[:at] + bytes([value]) + flash[at + 1:]


def writes(run: Run) -> list:
    """(time, chip, register, value)"""
    return [tuple(map(int, found)) for found in re.findall(r"bus: (\d+) ms, chip (\d) (\d+)=(\d+)", run.log)]


def press(work: Path, flash: bytes, mhz: float, name: str, held: int = HELD) -> Run:
    digits = f"{int(mhz * 1000 + 1e-6):06d}"
    keys = [(3200 + 400 * i, "key", digit) for i, digit in enumerate(digits)]
    return Run(work, flash, [*keys, (PTT, "key", "PTT", held), (PTT + 700, "shot", "ptt"), (PTT + held + 1500, "off")], name, BUS="1")


def with_power(work: Path, flash: bytes, presses: int) -> bytes:
    """The two bands set to a power with the keys F and 6, from LOW 1: 4 presses give LOW 5, 6 give HIGH."""
    events, time = [], 3200
    for digits in ("145500", "433500"):
        for key in (*digits, *("F", "6") * presses):
            events.append((time, "key", key))
            time += 400 if len(events) % (6 + 2 * presses) != 6 else 1400      # F does nothing until the frequency is taken, half a second
    return Run(work, flash, [*events, (time + 3000, "off")], f"power-{presses}").flash


def power(run: Run) -> tuple:
    """Bias and gain, the highest ones of the transmission."""
    sent = [value for _, register, value in on_air(run) if register == 0x36 and value >> 8]
    return max((value >> 8 for value in sent), default=0), max((value & 63 for value in sent), default=0)


def on_air(run: Run) -> list:
    """Every write that takes part in a transmission: supply, output stage or bias."""
    return [(time, register, value) for time, chip, register, value in writes(run) if chip == 0 and
            (register == 0x33 and value & 0x20 or register == 0x30 and value & 8 or register == 0x36 and value & 0xFFC0)]


def tuned(run: Run, receiver: int = 0) -> list:
    """(time, MHz) each time the frequency changes."""
    low, found = 0, []
    for time, chip, register, value in writes(run):
        if chip == receiver and register == 0x38:
            low = value
        elif chip == receiver and register == 0x39:
            found.append((time, (value << 16 | low) / 1e5))
    return found


def official(dump: Path) -> dict:
    found = {}
    for part in factory_transmit.run(dump, ALLOWED).split("== frequency ")[1:]:
        lines = re.findall(r"BK4829 REG_(\w+)=(\w+)", re.search(r"-- transmit\n(.*?)-- stop", part, re.S)[1])
        found[int(part.split()[0]) / 1e5] = [(int(r, 16), int(v, 16)) for r, v in lines], [int(re.search(rf"power {n} bias (\d+)", part)[1]) for n in range(3)]
    return found


def compare(run: Run, mhz: float, wanted: list, bias: int) -> str:
    wanted = [(r, bias << 8 | v & 0xFF if r == 0x36 and v else v) for r, v in wanted]       # this power, instead of its high one
    log = [w for w in writes(run) if w[1] == 0]
    if not on_air(run):
        return "nothing is sent"
    first = next(i for i, w in enumerate(log) if w[0] >= PTT and w[2:] == (0x33, 0x8000))
    power = next(i for i, w in enumerate(log) if i > first and w[2] == 0x36 and w[3] >> 8)
    stop = next(i for i, w in enumerate(log) if i > power and w[2] == 0x36)
    sent = [f for time, f in tuned(run) if time <= log[power][0]][-1]
    if sent != mhz:
        return f"at {sent} MHz"
    switches = lambda pairs: [(r, v) for r, v in pairs if r in (0x30, 0x33, 0x36)]
    ours = switches(w[2:] for w in log[first:power + 1])
    if ours != switches(wanted):
        return f"order: {[(hex(r), hex(v)) for r, v in ours]}"
    state = {register: value for _, _, register, value in log[:power + 1] if register != 0x51}
    state[0x51] = next(w[3] for w in log[power:] if w[2] == 0x51)
    expected = {0x1F: PUMP, **dict(wanted)}
    different = {hex(r): (hex(state[r]), hex(expected[r])) for r, mask in AIR.items() if (state[r] ^ expected[r]) & mask}
    if different:
        return f"registers: {different}"
    times = [next(w[0] for w in log[first:] if w[2:] == pair) for pair in ((0x30, 0xC1FE), ours[-2], ours[-1])]
    if not (10 <= times[1] - times[0] <= 15 and 5 <= times[2] - times[1] <= 10):
        return f"waits: {times}"
    down = [next(w for w in log[stop:] if w[2] == 0x33 and not w[3] & bit ^ value) for bit, value in ((0x20, 0), (0x10, 0x10))]
    if log[stop][3] != 0x80 or down[0][0] - log[stop][0] < 10 or down[1][0] - down[0][0] < 10 or log[stop][0] < PTT + HELD:
        return f"end: {log[stop]}, {down}"
    if any(w[2] == 0x33 and w[3] & 0x30 == 0x30 for w in log) or on_air(run)[-1][0] > down[0][0]:
        return "both supplies, or still on after the end"
    return ""


def all_of(function, items) -> list:
    with ThreadPoolExecutor(6) as pool:
        return list(pool.map(function, items))


fusion, custom = work_dir(), work_dir()
all_of(lambda job: build(*job), ((fusion, "Fusion"), (custom, "Custom")))
RADIOS = {"6.x": last_dump("flash"), "5.x": sorted(DUMPS.glob("tk11-boot5-flash-*.bin"))[-1]}
flash = first_start(RADIOS["6.x"], work_dir())        # the same settings for both, on frequencies and not on channels
flash, *POWERS = [flash, *all_of(lambda presses: with_power(fusion, flash, presses), range(1, 7))]      # LOW 1, then LOW 2 to HIGH
FACTORY = slice(0x90000, 0xA1000)

for name, dump in RADIOS.items():
    factory = official(dump)
    for n, level in enumerate(LEVELS):
        start = POWERS[3 + n][:FACTORY.start] + dump.read_bytes()[FACTORY] + POWERS[3 + n][FACTORY.stop:]
        wrong = [f"{mhz}: {problem}" for mhz, problem in zip(ALLOWED, all_of(
            lambda mhz: compare(press(fusion, start, mhz, f"{name}-{n}-{mhz}"), mhz, factory[mhz][0], factory[mhz][1][n]), ALLOWED)) if problem]
        check(f"{name} radio, {level}, {len(ALLOWED)} frequencies: as the official firmware, bias "
              + " ".join(str(factory[mhz][1][n]) for mhz in ALLOWED), not wrong, wrong)

factory = official(RADIOS["6.x"])
for mhz, levels in LOWER.items():
    wanted = [((factory[mhz][1][0] * percent + 50) // 100, gain) for percent, gain in levels]
    got = all_of(lambda n: power(press(fusion, ([flash] + POWERS)[n], mhz, f"lower-{n}-{mhz}")), range(4))
    check(f"LOW 1 to LOW 4 at {mhz} MHz: bias and gain {wanted}", got == wanted, got)

run = press(fusion, flash, 145.5, "microphone")
pins = [tuple(map(int, found)) for found in re.findall(r"sound: (\d+) ms, C12 output (\d), level (\d)", run.log)]
settled = [pin for pin in pins if pin[0] > 100]
check("the sound of the processor stays cut from the microphone: pin C12 driven low from the start, as the official firmware",
      on_air(run) and pins and pins[-1][1:] == (1, 0) and not settled, pins)

for one_push in (0, 1):
    start = setting(flash, 0xA15F, one_push)
    events = [(PTT, "burst"), (PTT, "key", "PTT", 1400), (PTT + 2000, "break"),
              (PTT + 2000, "key", "PTT", 500), (PTT + 3000, "burst"), (PTT + 3900, "off")]
    sent = on_air(Run(fusion, start, events, f"serial-{one_push}", BUS="1"))
    check(f"PTT mode {one_push}: serial burst inhibits a held PTT until release, an isolated break allows a new press",
          sent and PTT + 2000 <= sent[0][0] < PTT + 2200, sent[:3])

high = POWERS[5]
unlocked = setting(high, F_LOCK, F_LOCK_NONE)
for what, start in (("", high), (", all the frequencies unlocked in the menu", unlocked)):
    runs = all_of(lambda mhz: press(fusion, start, mhz, f"refused-{len(what)}-{mhz}"), REFUSED)
    check(f"{len(REFUSED)} other frequencies refused at high power{what}", not any(map(on_air, runs)), [m for m, r in zip(REFUSED, runs) if on_air(r)])
    missed = [mhz for mhz, run in zip(REFUSED, runs)
              if mhz - CONVERTED.get(mhz, 0) not in [f for _, f in tuned(run)]
              or mhz in CONVERTED and CONVERTED[mhz] not in [f for _, f in tuned(run, 1)]]
    check("  and the radio was on each of them", not missed, missed)
check("136.5 MHz refused by the default plan of F Lock, sent with everything unlocked",
      [bool(on_air(press(fusion, start, 136.5, f"edge-{n}"))) for n, start in enumerate((high, unlocked))] == [False, True])


def without_tx_lock(work: Path, flash: bytes, mhz: float) -> bytes:
    """TXLock off for this frequency: typed first, so that the radio saves it, then changed in its record."""
    digits = f"{round(mhz * 1000):06d}"
    run = Run(work, flash, [*((3200 + 400 * i, "key", digit) for i, digit in enumerate(digits)), (9000, "off")], f"no-lock-{mhz}")
    saved = bytearray(common.settled(run.flash))  # VFO edits may span several log entries
    record, found, at = round(mhz * 1e5).to_bytes(4, "little"), 0, -1
    while (at := saved.find(record, at + 1)) >= 0:
        if at > 0xB0000 and saved[at + 12] & 0x40 and saved[at + 13:at + 16] == b"\x00\x04\x00":
            saved[at + 12] &= ~0x40
            found += 1
    assert found, f"no record for {mhz} MHz"
    return bytes(saved)


plan = setting(high, F_LOCK, F_LOCK_CE)            # 144 to 146 and 430 to 440 MHz
inside, outside, never = (144, 145.5, 430, 439.9875), (143.9875, 146, 155, 429.9875, 440, 446), (50, 222, 300, 500)
runs = all_of(lambda mhz: press(fusion, plan, mhz, f"plan-{mhz}"), inside + outside)
check("F Lock on CE: sent inside its plan, refused outside", [bool(on_air(r)) for r in runs] == [True] * len(inside) + [False] * len(outside),
      [m for m, r in zip(inside + outside, runs) if on_air(r)])
runs = all_of(lambda mhz: press(fusion, without_tx_lock(fusion, plan, mhz), mhz, f"tx-lock-off-{mhz}"), outside + never)
check("  TXLock off: sent outside its plan too, but never out of the two bands", [bool(on_air(r)) for r in runs] == [True] * len(outside) + [False] * len(never),
      [m for m, r in zip(outside + never, runs) if on_air(r)])
check("nothing sent with everything locked", not on_air(press(fusion, setting(flash, F_LOCK, F_LOCK_ALL), 145.5, "locked")))

BAD = {"blank": b"\xff" * 16, "zeros": bytes(16), "too strong": bytes([90, 90, 90, 132, 118, 100, 162, 168, 168, 63]),
       "low above medium": bytes([70, 58, 53, 60, 57, 50, 162, 168, 168, 63]), "gain too high": bytes([70, 58, 53, 132, 118, 100, 162, 168, 168, 64])}
for what, record in BAD.items():
    broken = {band: flash[:at] + record + flash[at + len(record):] for band, at in CALIBRATION.items()}
    runs = all_of(lambda case: press(fusion, broken[case[0]], case[1], f"bad-{what}-{case[0]}-{case[1]}"),
                  [("136-174", 145.5), ("400-470", 433.5), ("136-174", 433.5), ("400-470", 145.5)])
    check(f"calibration {what}: this band is refused, the other works", [bool(on_air(r)) for r in runs] == [False, False, True, True])

runs = all_of(lambda units: press(fusion, setting(high, TIME_OUT, units), 145.5, f"long-{units}", 75000), (5, 11, 179))
lasts = [sent[-1][0] - sent[0][0] if (sent := on_air(run)) else 0 for run in runs]
check(f"PTT held for 75 s with TxTOut on 30 s, 1 minute and 15 minutes: it stops after {', '.join(f'{last / 1000:.1f}' for last in lasts)} s",
      all(low < last < high_ for last, (low, high_) in zip(lasts, ((29000, 31500), (59000, 61500), (74500, 76500)))), lasts)

cases = {"TX BAND": (flash, 222), "TX CALIB": (flash[:0xA02A0] + b"\xff" * 16 + flash[0xA02B0:], 145.5),
         "TX F LOCK": (setting(flash, F_LOCK, F_LOCK_ALL), 145.5)}
screens = {what: press(fusion, *case, what.replace(" ", "")).shots["ptt"] for what, case in cases.items()}
plain = press(custom, flash, 145.5, "plain").shots["ptt"]
if len(sys.argv) > 1:
    picture([*screens.values(), plain], Path(sys.argv[1]))
check("each refusal says why on the screen, Custom says TX DISABLE", len({*screens.values(), plain}) == 4)

app = build_app(fusion, "Sender", """#include "app_api.h"
__attribute__((used)) void app_main(const app_api_t *api) {
    api->tx_power(2); api->tx_set_params(); api->tx_carrier(true); api->tx_tone(1000); api->delay_ms(500); api->tx_prepare(); api->tx_carrier(true);
    api->delay_ms(500); api->tx_end();
}
""")
for mhz, allowed in ((145.5, True), (222, False)):
    cable = Cable(fusion, press(fusion, flash, mhz, f"before-app-{mhz}").flash, f"app-{mhz}")
    done = subprocess.run([sys.executable, "-B", str(ROOT / "tk11/tools/install_app.py"), "--port", cable.port, str(app)], capture_output=True, text=True)
    with_app = cable.unplug()
    run = Run(fusion, with_app, [(3500, "key", "F"), (3800, "key", "7"), (5000, "key", "MENU"), (9000, "off")], f"app-run-{mhz}", BUS="1")
    keyed, sent = [w for w in writes(run) if w[1:] == (0, 0x37, 0x9D1F)], on_air(run)
    check(f"an app at {mhz} MHz: {'on the air for about a second, then off' if allowed else 'nothing is sent'}",
          keyed and run.crashes == 0 and (bool(sent) and sent[-1][0] - sent[0][0] < 1500 if allowed else not sent),
          (done.stdout, done.stderr, len(keyed), sent[:3], sent[-3:]))

# The driver alone, if the rest of the firmware went wrong: each write to the supply, the output stage and the bias
source = (APP / "driver/bk4829.c").read_text()
for name, body in {"static void Bus_Write(uint32_t Chip, uint8_t Register, uint16_t Data)":
                   '    if (Register == 0x33) chips[Chip == RX1] = Data; if (Chip == RX0) printf(" %02X:%04X", Register, Data);',
                   "static uint16_t Bus_Read(uint32_t Chip, uint8_t Register)": "    return 0;", "static void Bus_Init(void)": "",
                   "static uint32_t Bus_Select(uint32_t Chip)": "    return 0;", "static void Bus_Deselect(uint32_t Chip, uint32_t Primask)": ""}.items():
    start = source.index(name + "\n{")
    source = source[:start] + f"{name}\n{{\n{body}\n}}\n" + source[source.index("\n}\n", start) + 3:]
source = re.sub(r"__asm volatile\([^;]*?\)\s*$", "", source, flags=re.M)
work = work_dir()
(work / "bk4829_bus.inc").write_text("#include <stdio.h>\n#include <stdint.h>\nstatic uint16_t chips[2];\n" + source)
common.build(work / "driver", ["front_end.c"], ["driver/factory.c"], ["-I", str(work)])
(work / "factory").write_bytes(flash[FACTORY])


def driver(*commands) -> list:
    """For each command, whether something of a transmission was sent, and what is on after it."""
    done = subprocess.run([str(work / "driver"), str(work / "factory")], input="\n".join(["init 0 0", *commands]), capture_output=True, text=True)
    assert done.returncode == 0 and not done.stderr, done.stderr[:800]
    now, found = {0x30: 0, 0x33: 0, 0x36: 0}, []
    for line in done.stdout.splitlines():
        sent = [(int(r, 16), int(v, 16)) for r, v in re.findall(r" (\w\w):(\w{4})", line)]
        now.update(pair for pair in sent if pair[0] in now)
        found.append((any(r == 0x33 and v & 0x20 or r == 0x30 and v & 8 or r == 0x36 and v & 0xFFC0 for r, v in sent),
                      (now[0x30] >> 3 & 1, now[0x33] >> 5 & 1, now[0x36] >> 8)))
    return found[1:]


LIMIT = official(RADIOS["6.x"])[145.5][1][2]
KEY = ["pin 0 0", "write 48 49662", "pin 1 1"]       # receiver off, REG_30=C1FE, supply of the transmitter
got = driver("tune 14550000 0", *KEY, "power 59 63", "write 54 65535", "write 51 65535")
check("driver: nothing without the PTT", not any(sent for sent, _ in got), got)
got = [driver(f"tune {round(mhz * 1e5)} 0", "grant 1 0", *KEY, "power 59 63", "write 54 65535", "write 51 65535") for mhz in REFUSED]
check("driver: nothing out of the bands, even with the PTT", not any(sent for run in got for sent, _ in run), got)
got = driver("tune 14550000 0", "grant 1 0", *KEY, "power 59 63", "tune 60000000 0", "grant 1 0", *KEY, "power 59 63")
check("driver: moving from TX to 600 MHz cuts power and never keys the 150 MHz IF",
      got[5][1] == (1, 1, 59) and all(state == (0, 0, 0) for _, state in got[6:]), got)
got = driver("tune 14550000 0", "grant 1 0", *KEY, "power 59 63", "write 54 65535", "tune 17500000 0")
check("driver: with both, it transmits, and the bias never goes above the high power of the factory", got[5][1] == (1, 1, 59) and got[6][1] == (1, 1, LIMIT), got)
check("driver: tuned out of the band, everything is cut", got[7][1] == (0, 0, 0), got)
got = driver("tune 14550000 0", "grant 1 0", *KEY, "power 59 63", "grant 0 0", "power 59 63", "write 48 49662", "write 51 65535")
check("driver: the PTT released, everything is cut and stays so", got[5][1] == (1, 1, 59) and got[6][1] == (0, 0, 0) and got[-1][1] == (0, 0, 0), got)

runs = all_of(lambda mhz: press(custom, flash, mhz, f"custom-{mhz}"), (145.5, 433.5))
check("Custom only receives: it sends nothing", not any(map(on_air, runs)) and all(writes(r) for r in runs))
print("ALL GOOD" if good else "SOME FAILED")
sys.exit(not good)
