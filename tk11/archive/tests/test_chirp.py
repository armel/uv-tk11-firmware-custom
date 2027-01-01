#!/usr/bin/env python3
"""Tries the CHIRP driver of the TK11 with the real modules of CHIRP and the real code of the firmware.

The driver talks to the fake TK11 (sources/sim.c) through a pseudo-terminal, as CHIRP does with a
cable. Then sources/startup.c starts the firmware on the flash that results, and tells what the
firmware made of it. No real radio is touched.

    tk11/flash/.venv/bin/python tk11/archive/tests/test_chirp.py [DRIVER]

DRIVER is ../uv-k1-k5v3-chirp-driver/f4hwn.chirp.tk11.v8.0.0.py by default. The test is skipped
when CHIRP or the driver is not on this computer."""

import random
import re
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ProcessPoolExecutor
from multiprocessing import get_context
from pathlib import Path

sys.dont_write_bytecode = True
import chirp_app
from common import APP, ROOT, build, settled

DRIVER = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT.parent / "uv-k1-k5v3-chirp-driver/f4hwn.chirp.tk11.v8.0.0.py"
try:
    if not DRIVER.exists():
        raise chirp_app.Unavailable(f"there is no {DRIVER}")
    chirp_app.start()
except chirp_app.Unavailable as reason:
    print(f"SKIPPED: {reason}")
    sys.exit(0)

import serial
import test_serial
from chirp import chirp_common, directory, errors, memmap, settings
from test_serial import REAL, WORK, Case

CONFIG = 0x159000                                       # Config M: 11 sectors, in the order of the EEPROM
CHANNELS, ROUNDS = 1024, 180
driver = chirp_app.load_driver(DRIVER)
Radio = driver.TK11RadioF4HWN


# ---------------------------------------------------------------- the radio

def new_radio(port=None):
    radio = Radio(port)
    radio.status_fn = lambda status: None
    return radio


def connect(name: str, flash: bytes, change) -> bytes:
    """Downloads, lets change() work on the image, uploads. Returns the flash of the radio, without the log of the changes."""
    case = Case(name, image=flash)
    with serial.Serial(case.port, 38400, timeout=0.25) as port:
        radio = new_radio(port)
        radio.sync_in()
        change(radio)
        radio.sync_out()
    case.process.wait(5)                                # the driver ends with the order to restart
    case.stop()
    assert case.writes == 0 or CONFIG <= case.low and case.high <= CONFIG + 0xB000, "wrote outside Config M"
    return settled(case.after)


def download(name: str, flash: bytes):
    case = Case(name, image=flash)
    with serial.Serial(case.port, 38400, timeout=0.25) as port:
        radio = new_radio(port)
        radio.sync_in()
    case.stop()
    assert case.untouched(), "a download wrote something"
    return radio


def reopen(flash: bytes):
    """The same as a download, without the cable: see same_bytes()."""
    radio = new_radio()
    radio._mmap = memmap.MemoryMapBytes(flash[CONFIG:CONFIG + driver.MEM_SIZE])
    radio.process_mmap()
    return radio


def edit(name: str, turn: int, flash: bytes, change) -> bytes:
    """connect() one time out of ten. Otherwise the image goes straight to the flash, which is faster."""
    if turn % 10 == 0:
        return connect(f"{name} {turn}", flash, change)
    radio = reopen(flash)
    change(radio)
    image = bytes(radio.get_mmap().get_packed())
    return flash[:CONFIG] + image[:driver.PROG_SIZE] + flash[CONFIG + driver.PROG_SIZE:]


def startup(flash: bytes, after: Path | None = None) -> dict:
    """What the firmware reads when it starts on this flash."""
    with tempfile.NamedTemporaryFile(dir=WORK) as image:
        image.write(flash)
        image.flush()
        run = subprocess.run([WORK / "startup", image.name, *([after] if after else [])], check=True,
                             capture_output=True, encoding="latin-1")
    return dict(line.split("=", 1) for line in run.stdout.splitlines())


def differences(got: dict, want: dict) -> list:
    return [f"{k}: {got.get(k)} instead of {want.get(k)}" for k in sorted({*got, *want}) if got.get(k) != want.get(k)]


# ---------------------------------------------------------------- settings

def index(value):
    return value.get_options().index(str(value))


def number(value):
    return int(str(value))


def truth(value):
    return int(bool(value))


def text(value):
    return str(value).strip()


def title(value):
    return str(value).rstrip()


# Setting of the driver: variable of the firmware, and how to read the choice shown by CHIRP
SIMPLE = {
    "my_call": ("MyCall", lambda v: text(v).upper()), "aprs_rx": ("AprsRx", truth),
    "aprs_ack": ("AprsAk", truth), "aprs_bcn": ("AprsBn", truth),
    "rf_log": ("RfLog", truth), "set_fnt": ("gSetting_set_fnt", index),
    "set_contrast": ("gSetting_set_ctr", number),
    "set_inv": ("gSetting_set_inv", index), "set_lck": ("gSetting_set_lck", index), "set_met": ("gSetting_set_met", index),
    "set_gui": ("gSetting_set_gui", index), "set_tmr": ("gSetting_set_tmr", index), "set_off_tmr": ("gSetting_set_off", index),
    "set_nfm": ("gSetting_set_nfm", index), "set_rxa_fm": ("gSetting_set_audio_fm", index),
    "set_rxa_am": ("gSetting_set_audio_am", index), "set_rxg": ("gSetting_set_rxg", index), "set_key": ("SET_KEY", index),
    "set_scn": ("gSetting_set_scn", index), "set_sav": ("gSetting_set_sav", index), "set_menu_lock": ("MENU_LOCK", index),
    "squelch": ("SQUELCH_LEVEL", number), "call_channel": ("CHAN_1_CALL", index), "auto_keypad_lock": ("AUTO_KEYPAD_LOCK", index),
    "battery_save": ("BATTERY_SAVE", index), "scan_resume_mode": ("SCAN_RESUME_MODE", index),
    "battery_text": ("gSetting_battery_text", index), "channel_display_mode": ("CHANNEL_DISPLAY_MODE", index),
    "welcome_mode": ("POWER_ON_DISPLAY_MODE", index), "logo1": ("Logo[0]", title), "logo2": ("Logo[1]", title),
    "backlight_time": ("BACKLIGHT_TIME", index), "backlight_max": ("BACKLIGHT_MAX", index),
    "backlight_on_TX_RX": ("gSetting_backlight_on_tx_rx", index), "button_beep": ("BEEP_CONTROL", truth),
    "ste": ("TAIL_TONE_ELIMINATION", truth), "TX_VFO": ("TX_VFO", index), "key_lock": ("KEY_LOCK", truth),
    "VFO_A_chn": ("ScreenChannel[0]", index), "VFO_B_chn": ("ScreenChannel[1]", index),
    "live_DTMF_decoder": ("gSetting_live_DTMF_decoder", truth), "int_350en": ("gSetting_350EN", truth),
    "set_pwr": ("gSetting_set_pwr", index), "set_ptt": ("gSetting_set_ptt", index), "set_tot": ("gSetting_set_tot", index),
    "set_eot": ("gSetting_set_eot", index), "mic_gain": ("MIC_SENSITIVITY", index), "mic_bar": ("gSetting_mic_bar", truth),
    "roger_beep": ("ROGER", index), "rp_ste": ("REPEATER_TAIL_TONE_ELIMINATION", index), "int_flock": ("gSetting_F_LOCK", index),
    "dtmf_first_code_persist_time": ("DTMF_FIRST_CODE_PERSIST_TIME", number),
    "dtmf_hash_persist_time": ("DTMF_HASH_CODE_PERSIST_TIME", number), "dtmf_code_persist_time": ("DTMF_CODE_PERSIST_TIME", number),
    "dtmf_code_interval_time": ("DTMF_CODE_INTERVAL_TIME", number), "dtmf_preload_time": ("DTMF_PRELOAD_TIME", number),
    "dtmf_dtmf_up_code": ("DTMF_UP_CODE", text), "dtmf_dtmf_down_code": ("DTMF_DOWN_CODE", text),
    "dtmf_side_tone": ("DTMF_SIDE_TONE", truth), "slPriorEnab": ("SCAN_LIST_ENABLED", truth),
    "slPriorCh1": ("SCANLIST_PRIORITY_CH[0]", index), "slPriorCh2": ("SCANLIST_PRIORITY_CH[1]", index),
    "Battery_type": ("BATTERY_TYPE", index), "set_nav": ("SET_NAV", index),
}
KEYS = {"key1_shortpress_action": "KEY_1_SHORT_PRESS_ACTION", "key1_longpress_action": "KEY_1_LONG_PRESS_ACTION",
        "key2_shortpress_action": "KEY_2_SHORT_PRESS_ACTION", "key2_longpress_action": "KEY_2_LONG_PRESS_ACTION",
        "keyM_longpress_action": "KEY_M_LONG_PRESS_ACTION"}
ADVANCED = {"Battery_type", "set_nav", *(f"dbm_corr_{i}" for i in range(7))}


def names_of_actions() -> dict:
    """Names of the key actions in the firmware's menu, and their numbers."""
    plain = lambda s: re.sub(r"\W", "", s.replace("\\n", "")).upper()
    numbers = dict(re.findall(r"(ACTION_OPT_\w+)\s*=\s*(\d+)", (APP / "settings.h").read_text()))
    return {plain(name): int(numbers[action]) for action, name in
            re.findall(r'X\((ACTION_OPT_\w+),\s*"([^"]*)"\)', (APP / "ui/menu.c").read_text())}


ACTIONS = names_of_actions()


def leaves(group):
    for element in group:
        if isinstance(element, settings.RadioSetting):
            if element.value.get_mutable():
                yield element
        else:
            yield from leaves(element)


def expected(elements: dict) -> dict:
    """What the firmware must read for the choices shown by CHIRP."""
    want, mask = {}, 0
    for name, element in elements.items():
        value = element.value
        if name in SIMPLE:
            want[SIMPLE[name][0]] = str(SIMPLE[name][1](value))
        elif name in KEYS:
            want[KEYS[name]] = str(ACTIONS[re.sub(r"\W", "", str(value)).upper()])
        elif name.startswith("dbm_corr_"):
            want[f"dBmCorrTable[{name[9:]}]"] = str(number(value))
        elif name.startswith("FM_"):
            want[f"gFM_Channels[{int(name[3:]) - 1}]"] = text(value).replace(".", "") or "65535"
        elif name.startswith("listname"):
            want[f"gListName[{name[8:]}]"] = text(value).ljust(3) if text(value) else "\xff" * 3
        elif name.startswith("scanmix_list_"):
            mask |= truth(value) << int(name[13:])
        elif name == "tot":                             # "1 min : 30 sec", in steps of 5 seconds
            minutes, seconds = (re.search(rf"(\d+) {unit}", str(value)) for unit in ("min", "sec"))
            total = (int(minutes[1]) * 60 if minutes else 0) + (int(seconds[1]) if seconds else 0)
            want["TX_TIMEOUT_TIMER"] = str(total // 5 - 1)
        elif name == "vox":                             # off: the radio keeps the level
            want["VOX_SWITCH"] = str(int(index(value) > 0))
            if index(value):
                want["VOX_LEVEL"] = str(index(value) - 1)
        elif name == "slDef":
            want["SCAN_LIST_DEFAULT"] = str({"ALL": 25, "MIX": 26}.get(str(value), index(value) + 1))
        else:
            assert name in ("backlight_min", "rx_mode", "upload_advanced"), f"the test does not know {name}"
    want["SCAN_LIST_MIX_MASK"] = str(mask)
    low, high = (index(elements[f"backlight_{x}"].value) for x in ("min", "max"))
    want["BACKLIGHT_MIN"] = str(low if low < high else 0)
    mode, main = index(elements["rx_mode"].value), index(elements["TX_VFO"].value) + 1      # ACTION_SetRxMode()
    want["DUAL_WATCH"] = str(3 if mode >= 4 else main * (mode & 1))
    want["CROSS_BAND_RX_TX"] = str(main if mode in (2, 3, 5) else 0)
    for i, vfo in enumerate("AB"):
        channel = index(elements[f"VFO_{vfo}_chn"].value)
        want[f"{'MrChannel' if channel < CHANNELS else 'FreqChannel'}[{i}]"] = str(channel)
    return want


def choose(element, turn: int, dice: random.Random) -> None:
    """Another value, so that the turns go through every choice of every list but the channels."""
    name, value = element.get_name(), element.value
    if isinstance(value, settings.RadioSettingValueBoolean):
        element.value = bool(dice.getrandbits(1))
    elif isinstance(value, settings.RadioSettingValueList):
        options = value.get_options()
        if name == "int_flock":
            options = options[:10]                      # the last one is refused, see refusals()
        element.value = options[(turn * (7 if len(options) == CHANNELS + 7 else 1) + len(name)) % len(options)]
    elif isinstance(value, settings.RadioSettingValueInteger):
        low, high, step = value.get_min(), value.get_max(), value.get_step()
        element.value = low + (turn + len(name)) % ((high - low) // step + 1) * step
    elif name.startswith("FM_"):
        element.value = dice.choice(["", "65.0", "108.0", f"{dice.randint(650, 1080) / 10}", f"{dice.randint(875, 1080) / 10}"])
    elif name == "my_call":
        element.value = "".join(dice.choices("ABCXYZabz019/", k=dice.randint(0, 10)))
    elif name.startswith("dtmf_dtmf_"):
        element.value = "".join(dice.choices("0123456789ABCD*#", k=dice.randint(1, 16)))
    elif name.startswith("listname"):
        element.value = "".join(dice.choices("ABCxyz019-", k=dice.randint(0, 3)))
    else:
        assert name in ("logo1", "logo2"), name
        element.value = "".join(dice.choices("ABC xyz 019 -/", k=dice.randint(0, 12)))


def settings_turn(turn: int) -> list:
    dice, wrong = random.Random(turn), []
    flash = REAL if turn % 4 < 2 else BLANK
    before, advanced = STARTED[flash], turn % 3 > 0

    def change(radio):
        nonlocal want
        top = radio.get_settings()
        elements = {e.get_name(): e for e in leaves(top)}
        elements["upload_advanced"].value = advanced
        for name, element in elements.items():
            if name != "upload_advanced":
                choose(element, turn, dice)
        if not any(e.value for n, e in elements.items() if n.startswith("scanmix_")):
            wrong.append("an empty mix is possible")
        radio.set_settings(top)
        want = expected(elements)
        if not advanced:                                # not asked for: those must keep their value
            want.update({k: v for k, v in before.items() if k.startswith("dBmCorr") or k in ("BATTERY_TYPE", "SET_NAV")})

    want = {}
    after = edit("settings", turn, flash, change)
    got = startup(after)
    wrong += differences({k: v for k, v in got.items() if k in want}, want)
    wrong += [f"changed as well: {k}" for k in got if k not in want and got[k] != before.get(k)
              and not k.startswith(("MrChannel", "FreqChannel"))
              and not (k in ("F5A", "F5B") and got["gSetting_350EN"] == "0")]       # not received then
    # A second visit of the driver shows the same choices
    shown = expected({e.get_name(): e for e in leaves(reopen(after).get_settings())})
    wrong += [f"shown again, {line}" for line in differences({k: v for k, v in shown.items() if k in got}, {k: got[k] for k in shown})]
    return wrong


def unchanged(name: str, flash: bytes) -> list:
    """Opens every page of CHIRP and saves without changing anything."""
    def change(radio):
        radio.set_settings(radio.get_settings())
        for n in range(1, CHANNELS + 15):
            radio.set_memory(radio.get_memory(n))

    got = startup(connect(name, flash, change))
    want = dict(STARTED[flash])
    for k in ("SCANLIST_PRIORITY_CH[0]", "SCANLIST_PRIORITY_CH[1]", "CHAN_1_CALL"):
        if want[k] == "65535":                          # never chosen: "None", and the first channel
            want[k] = "0" if k == "CHAN_1_CALL" else str(CHANNELS)
    return differences(got, want)


def refusals() -> list:
    wrong, radio = [], reopen(b"\xff" * len(REAL))
    elements = {e.get_name(): e for e in leaves(radio.get_settings())}
    try:
        elements["int_flock"].value = driver.FLOCK_LIST[10]
        wrong.append("UNLOCK ALL is accepted")
    except settings.InvalidValueError:
        pass
    elements["FM_1"].value, elements["FM_2"].value, elements["FM_3"].value = "64.9", "108.1", "abc"
    radio.set_settings(settings.RadioSettings(*[elements[f"FM_{i}"] for i in (1, 2, 3)]))
    wrong += [f"FM station {i + 1} accepted" for i in range(3) if radio._memobj.fmfreq[i] != 0xFFFF]
    return wrong


# ---------------------------------------------------------------- memories

STEPS = [250, 500, 625, 1000, 1250, 2500, 833, 1, 5, 10, 25, 50, 100, 125, 900, 1500, 2000, 3000, 5000, 10000, 12500, 20000, 25000, 50000]
EDGES = [150000, 107999990, 108000000, 136999990, 137000000, 173999990, 174000000, 349999990, 350000000, 399999990,
         400000000, 469999990, 470000000, 579999990, 580000000, 629999990, 630000000, 630000010,
         650000000, 680000000, 700000000, 730000000, 759999990, 760000000, 839999990, 840000000, 1300000000]
STARTS = [0, 108000000, 137000000, 174000000, 350000000, 400000000, 470000000]
OUTSIDE = [0, 149990, 1300000010]


def tones() -> tuple:
    source = (APP / "dcs.c").read_text()
    numbers = lambda name: [int(x, 0) for x in re.findall(r"0x[0-9A-F]+|\d+", re.search(name + r"\[\w+\] = \{(.*?)\};", source, re.S)[1])]
    dcs = [code | (0x100 if i >= 64 else 0) for i, code in enumerate(numbers("DCS_OptionsLow"))]
    return numbers("CTCSS_Options"), dcs


CTCSS, DCS = tones()


def code(mode, value, polarity) -> str:
    """Type of code and number, as in the firmware: none, CTCSS, DCS, reversed DCS."""
    if mode == "Tone":
        return f"1 {CTCSS.index(round(value * 10))}"
    if mode == "DTCS":
        return f"{3 if polarity == 'R' else 2} {DCS.index(int(str(value), 8))}"
    return "0 0"


def line(mem) -> str:
    """The same memory, as startup.c prints it."""
    extra = lambda name: int(mem.extra[name].value) if mem.extra and name in mem.extra else 0
    offset = mem.offset // 10
    transmit = mem.freq // 10 + {"": 0, "+": offset, "-": -offset}[mem.duplex]
    tx, rx = chirp_common.split_tone_encode(mem)
    names = [str(level) for level in driver.TK11_POWER_LEVELS]
    return " ".join(map(str, [
        transmit if extra("frev") else mem.freq // 10, offset, ["", "+", "-"].index(mem.duplex),
        {"FM": 0, "NFM": 0, "AM": 1, "NAM": 1, "USB": 2}[mem.mode], int(mem.mode in ("NFM", "NAM", "USB")),
        STEPS.index(round(mem.tuning_step * 100)), names.index(str(mem.power)), extra("txLock"), extra("busyChLockout"),
        extra("frev"), extra("pttid"), code(*rx), code(*tx), extra("compander")]))


def random_memory(radio, place: int, dice: random.Random, freq: int | None = None):
    features = radio.get_features()
    mem = radio.get_memory(place)
    mem.empty = False
    if freq is None:
        band = (place - CHANNELS - 1) // 2 if place > CHANNELS else dice.randrange(len(STARTS))
        low = max(STARTS[band], 1000000)
        high = STARTS[band + 1] - 10 if band + 1 < len(STARTS) else 1300000000
        freq = dice.randint(low // 10, high // 10) * 10
        if band == 1:  # Generate valid airband channels for the round-trip test.
            freq -= freq % 25000
    mem.freq, mem.mode = freq, dice.choice(features.valid_modes)
    mem.tuning_step = dice.choice(features.valid_tuning_steps)
    if place > CHANNELS:                                # the firmware rounds the frequency of a VFO to its step
        mem.tuning_step = 0.01
    else:
        mem.name = "".join(dice.choices("ABC xyz 019-/", k=dice.randint(0, 10))).strip()
    mem.duplex = dice.choice(features.valid_duplexes)
    mem.offset = dice.choice([600000, 1600000, 7600000, 9400000]) if mem.duplex and 12000000 < freq < 1290000000 else 0
    if mem.duplex and not mem.offset:
        mem.duplex = ""
    if mem.duplex and radio._find_band(freq + (mem.offset if mem.duplex == "+" else -mem.offset)) is None:
        mem.duplex = ""
    mem.tmode = dice.choice(features.valid_tmodes)
    mem.cross_mode = dice.choice(features.valid_cross_modes)
    mem.rtone, mem.ctone = dice.choice(driver.CTCSS_TONES), dice.choice(driver.CTCSS_TONES)
    mem.dtcs, mem.rx_dtcs = dice.choice(features.valid_dtcs_codes), dice.choice(features.valid_dtcs_codes)
    mem.dtcs_polarity = dice.choice(features.valid_dtcs_pols)
    mem.power = dice.choice(features.valid_power_levels)
    for element in mem.extra:
        if place > CHANNELS and element.get_name() == "scanlists":
            continue
        value = element.value
        element.value = bool(dice.getrandbits(1)) if isinstance(value, settings.RadioSettingValueBoolean) else dice.choice(value.get_options())
    return mem


def memories_turn(turn: int) -> list:
    dice, wrong, want = random.Random(1000 + turn), [], {}
    flash = REAL if turn % 2 else BLANK

    def change(radio):
        places = dice.sample(range(1, CHANNELS + 1), 120) + [1, CHANNELS] + list(range(CHANNELS + 1, CHANNELS + 15))
        frequencies = dict(zip(places, EDGES)) if turn < 4 else {}
        for place in dict.fromkeys(places):
            mem = random_memory(radio, place, dice, frequencies.get(place))
            serious = [m for m in radio.validate_memory(mem) if isinstance(m, chirp_common.ValidationError)]
            if serious:
                wrong.append(f"{mem} refused: {serious}")
                continue
            radio.set_memory(mem)
            if place > CHANNELS:
                want["F%d%s" % divmod_vfo(place)] = line(mem)
            else:
                want[f"M{place}"] = line(mem)
                want[f"M{place}.name"] = mem.name
                want[f"M{place}.band"] = str(max(b for b, start in enumerate(STARTS) if start <= mem.freq))
                want[f"M{place}.scanlist"] = str(int(mem.extra["scanlists"].value))
        for place in dice.sample(sorted(p for p in places if p <= CHANNELS), 20):       # some are deleted again
            mem = radio.get_memory(place)
            mem.empty = True
            radio.set_memory(mem)
            for suffix in ("", ".name", ".band", ".scanlist"):
                want.pop(f"M{place}{suffix}", None)
        kept.update({n: radio.get_memory(n) for n in range(1, CHANNELS + 15)})

    def divmod_vfo(place):
        band, vfo = divmod(place - CHANNELS - 1, 2)
        return band + 1, "AB"[vfo]

    kept = {}
    after = edit("memories", turn, flash, change)
    got = startup(after, WORK / f"memories-{turn}.bin")
    channels = lambda values: {k: v for k, v in values.items() if re.match(r"[MF]\d", k)}
    others = lambda values: {k: v for k, v in values.items() if not re.match(r"[MF]\d", k)}
    have = channels(STARTED[flash])
    # On a VFO, the compander is the one of the band: the last of its two memories decides
    for band in range(1, 8):
        a, b = f"F{band}A", f"F{band}B"
        want[a] = want[a].rsplit(" ", 1)[0] + " " + want[b].rsplit(" ", 1)[1]
    wrong += differences(channels(got), {**{k: v for k, v in have.items() if k.startswith("F")}, **want})
    wrong += differences(others(got), others(STARTED[flash]))
    # After a start of the firmware, which rewrites what marks a deleted channel, the driver reads the same
    again = reopen(settled((WORK / f"memories-{turn}.bin").read_bytes()))
    for place, mem in kept.items():
        back = again.get_memory(place)
        if back.empty != mem.empty or not mem.empty and (line(back), back.name, str(back)) != (line(mem), mem.name, str(mem)):
            wrong.append(f"{back} instead of {mem}")
    return wrong


def edges() -> list:
    """Frequencies that the radio does not have, and VFO memories out of their band."""
    wrong, radio = [], reopen(b"\xff" * len(REAL))
    dice = random.Random(5)
    serious = lambda mem: any(isinstance(m, chirp_common.ValidationError) for m in radio.validate_memory(mem))
    for freq in EDGES + OUTSIDE:
        mem = random_memory(radio, 5, dice, freq)
        mem.duplex = ""
        if serious(mem) != (freq in OUTSIDE):
            wrong.append(f"{freq} Hz: {'refused' if serious(mem) else 'accepted'}")
    for place in range(CHANNELS + 1, CHANNELS + 15):
        for band, start in enumerate(STARTS):
            mem = random_memory(radio, place, dice, max(start, 150000))
            mem.duplex = ""
            if serious(mem) != (band != (place - CHANNELS - 1) // 2):
                wrong.append(f"memory {place}, {mem.freq} Hz")
    return wrong


def deleted_on_the_radio() -> list:
    """The firmware deletes a channel by its attributes only: its frequency stays."""
    flash = bytearray(connect("delete", BLANK, lambda radio: radio.set_memory(random_memory(radio, 7, random.Random(3)))))
    if download("before the deletion", bytes(flash)).get_memory(7).empty:
        return ["the channel was not written"]
    flash[CONFIG + 0x8000 + 12:CONFIG + 0x8000 + 14] = b"\x07\x00"
    assert "M7" not in startup(bytes(flash))
    return [] if download("after the deletion", bytes(flash)).get_memory(7).empty else ["still shown"]


# ---------------------------------------------------------------- the link

class Answers:
    """A serial port with a radio that only knows how to say hello."""

    def __init__(self, reply: bytes):
        self.orders, self.input, self.timeout = [], b"", 0
        body = driver.xorarr(reply)
        self.reply = b"\xab\xcd" + bytes([len(reply), 0]) + body + b"\0\0\xdc\xba"

    def write(self, data: bytes) -> int:
        self.orders.append(driver.xorarr(data[4:-2])[:2])
        self.input += self.reply
        return len(data)

    def read(self, size: int) -> bytes:
        data, self.input = self.input[:size], self.input[size:]
        return data


def other_radios() -> list:
    wrong = []
    hello = lambda a, b: b"\x15\x05\x24\x00" + b"F4HWN v8.0.0".ljust(16, b"\0") + bytes([0, 0, a, b]) + bytes(16)
    for name, reply, words in (("K1, or older build", hello(0, 0), "current build"), ("K10 Pro", hello(2, 2), "K10 Pro"),
                               ("unknown", hello(9, 0), "only supports"), ("short", hello(3, 0)[:20], "only supports")):
        for action in ("sync_in", "sync_out"):
            port, radio = Answers(reply), reopen(REAL)
            radio.pipe = port
            try:
                getattr(radio, action)()
                wrong.append(f"{name}: {action} accepted")
            except errors.RadioError as error:
                if words not in str(error):
                    wrong.append(f"{name}: {error}")
            if port.orders != [b"\x14\x05"]:
                wrong.append(f"{name}: orders {port.orders}")
    return wrong


def same_bytes() -> list:
    """The image is Config M, byte for byte, and to send it back unchanged writes nothing."""
    image = bytes(download("image", REAL).get_mmap().get_packed())
    wrong = [] if image == REAL[CONFIG:CONFIG + len(image)] and len(image) == driver.MEM_SIZE else ["not the bytes of the flash"]
    return wrong + ([] if connect("send back", REAL, lambda radio: None) == REAL else ["the flash changed"])


def image_file() -> list:
    """An image saved in a file is opened with this driver."""
    radio, path = download("file", REAL), WORK / "radio.img"
    radio.save(str(path))
    again = directory.get_radio_by_image(str(path))
    good = isinstance(again, Radio) and again.get_mmap().get_packed() == radio.get_mmap().get_packed()
    return [] if good else [f"opened as {type(again)}"]


# ---------------------------------------------------------------- all the tests

def turns(function, numbers) -> list:
    with ProcessPoolExecutor(6, get_context("fork")) as pool:     # processes: CHIRP is slow, in Python
        return [f"{n}: {w}" for n, wrong in zip(numbers, pool.map(function, numbers)) for w in wrong]


TESTS = {
    "the image is Config M, byte for byte": same_bytes,
    "an image file comes back to this driver": image_file,
    "other radios are refused before any other order": other_radios,
    "saved without any change, this radio": lambda: unchanged("unchanged", REAL),
    "saved without any change, new radio": lambda: unchanged("unchanged, new", BLANK),
    f"every setting, {ROUNDS} turns": lambda: turns(settings_turn, range(ROUNDS)),
    "values that are refused": refusals,
    "random memories, 40 turns": lambda: turns(memories_turn, range(40)),
    "limits of the bands": edges,
    "a channel deleted on the radio": deleted_on_the_radio,
}

if __name__ == "__main__":
    test_serial.build_radios()
    build(WORK / "startup", ["startup.c"],
          ["settings.c", "misc.c", "radio.c", "frequencies.c", "dcs.c", "app/fm.c", "app/dtmf.c", "driver/bk1080.c",
           "driver/factory.c", "driver/py25q16.c", "driver/eeprom_compat.c", "driver/crc.c"],
          # The driver also writes the FM stations: checked even if this firmware has no FM radio
          ["-DENABLE_FMRADIO", "-DENABLE_FMRADIO_EMBEDDED", "-Wl,-dead_strip", "-Wl,-undefined,dynamic_lookup"])
    # A radio that never started Fusion: its factory data, and no settings
    never = bytearray(REAL)
    never[0x0B0000:0x1FC000] = b"\xff" * (0x1FC000 - 0x0B0000)
    startup(bytes(never), WORK / "blank.bin")
    BLANK = settled((WORK / "blank.bin").read_bytes())
    # The dump may come from an earlier version: at its first start, the firmware then resets the locks, SetKey and SetInv
    startup(REAL, WORK / "real.bin")
    REAL = settled((WORK / "real.bin").read_bytes())
    STARTED = {flash: startup(flash) for flash in (REAL, BLANK)}

    print(f"Driver: {DRIVER.name}")
    failed = 0
    for name, test in TESTS.items():
        start = time.monotonic()
        try:
            wrong = test()
        except Exception as error:
            import traceback
            wrong = [traceback.format_exc()]
        failed += bool(wrong)
        print(f"{'FAIL' if wrong else 'ok  '} {name} ({time.monotonic() - start:.0f} s)", flush=True)
        for w in wrong[:12]:
            print(f"  {w}")
        if len(wrong) > 12:
            print(f"  and {len(wrong) - 12} more")
    print(f"{failed} FAILED" if failed else "ALL GOOD", f"({len(TESTS)} tests)")
    sys.exit(bool(failed))
