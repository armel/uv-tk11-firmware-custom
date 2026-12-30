#!/usr/bin/env python3
"""tk11/tools/slots.py with the simulated radio of emulator.py at the end of a simulated cable.
The firmware that was compiled last goes into slot 1, then starts from there.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_slots.py    (needs Docker and clang)
"""

import re
import signal
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

sys.dont_write_bytecode = True
import test_multiboot as mb
from common import ROOT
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
    expect(output, "exit 0", "🎉 Slot 1: Fusion v8.0.0", "✅ 1  Fusion           v8.0.0", "✅ M")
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
    outputs = session(case, "refused", ("--install", 4, IMAGE), ("--install", 0, IMAGE), ("--install", 1, other), ("--install", 1, k1))
    expect(outputs[0], "exit 1", "data that is not ours", "free_sector.py")
    expect(outputs[1], "exit 1", "slot M by itself")
    expect(outputs[2], "exit 1", "no multiboot", "--one-way")
    expect(outputs[3], "exit 1", "is neither an image for the TK11")
    assert mb.changed(logo, case.flash) <= {"config M"}
    outputs = session(case, "one-way", ("--install", 1, other, "--one-way", "--name", "Mine", "--firmware-version", "v9.8.7"))
    expect(outputs[0], "exit 0", "🎉 Slot 1: Mine v9.8.7")
    return "slot 4 with the original logo, slot M, a firmware without multiboot, one for the UV-K1"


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


def main() -> int:
    build(WORK)
    six, five = mb.prepare(False), mb.prepare(True)
    good = True

    def run(test, radio) -> tuple:
        case = radio.copy()
        case.adopted = radio.adopted
        try:
            return True, test(case)
        except AssertionError as error:
            return False, f"FAILED line {error.__traceback__.tb_next.tb_lineno}: {error}"

    with ThreadPoolExecutor(6) as pool:
        tests = [(whole_path, six), (whole_path, five), (bad_line, six), (refused, six), (interrupted, six), (empty_and_reset, six)]
        for (test, radio), result in zip(tests, [pool.submit(run, *each) for each in tests]):
            passed, text = result.result()
            good &= passed
            print(f"  {test.__name__:16} {'5.x' if radio.boot5 else '6.x'}  {text}", flush=True)
    print("ALL GOOD" if good else "FAILED")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
