# Sound Test

With the APRS receiver of `Fusion` on, a TK11 decodes the frames but its speaker stays silent, on the
main screen and in the APRS app (2026-12-29). Why? This small overlay
app looks for it, by ear and with figures. It is a trial, and it never transmits.

| Version | On a real radio |
| --- | --- |
| 0.1 | By ear, the speaker open without a squelch: **the noise is heard on all of its 12 lines** (2026-12-29). No setting of the modem silences the chip |
| 0.2 | With a voice on another radio: **the squelch opens on all of its 14 lines**, `4/4`, noise 8, no glitch (2026-12-29) |
| 0.2, by ear | With real APRS frames, the speaker always open: **heard on all the lines tried** (2026-12-29) |
| 0.3 | With real frames, while the modem takes data: **the squelch of the chip stays closed**, open 0 % of the time, noise 19 (32 at worst), **glitches 103 (255 at worst)** (2026-12-29) |

**The cause:** the squelch opens when the level, the noise and the glitches all pass. With the thresholds of this radio, at
levels 1 to 5, the noise must be under 40 to 52, and it is; the glitches under 20 to 37, and they are not. The modem
disturbs that count while it takes data. The sound is there all along, but the main screen and the APRS app only open
the speaker when the chip says that the squelch is open. The squelch `SOFT` of version 0.3 stayed closed too: it uses
the same three thresholds.

**The remedy,** in `App/app/aprs.c`: while the receiver runs, both limits of the glitches are 255
(`BK4819_SetSquelchGlitch()`), and the squelch decides on the level and the noise. On a real radio (2026-12-29) the
frames were heard, but the squelch also opened by itself with nobody there. The same table, at squelch level 1 on 433 MHz
(limits to open: noise 52, glitches 32; [capture](../../outputs/20261229-231503-screen.txt)), tells why:

| Row | Noise, average / worst | Glitches, average / worst | Level |
| --- | --- | --- | --- |
| Nobody, `NOISE` | 55 / 53 | 87 / 76 | -95 dBm |
| Nobody, `+ DATA` | 54 / **43** | 83 / 34 | -95 dBm |
| Frame, `+ DATA` | 19 / **31** | 112 / 255 | -24 dBm |

The glitches kept the squelch closed with nobody there. Without them, the limit of the noise must lie between 31 or 32 and
43: 37 to open and 42 to close, those of the original firmware for level 6 (`modem_squelch()`). Levels 6 to 9 keep
their own, level 0 stays always open. On a real radio (2026-12-29): the frames are heard, and nothing in between.

Also tried on a radio: `REG_70` = `00C3` in `Fusion` instead of `80E0`, no change.

## Build and install

```bash
tk11/archive/apps/soundtest/build.sh
```

```bash
tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX build/Apps/SoundTest.app
```

It works with the firmware already in the radio. To remove it: `--remove "Sound Test"`.

## Use

1. Tune the TK11 to a free frequency, in FM, with the squelch at 1 or more, silent when nobody transmits.
2. F then 7, `Sound Test`: page `FRAMES`. Wait ten seconds without transmitting.
3. Send five APRS frames from another radio, a few seconds apart. Are they heard, without the noise in between?
4. Two seconds after the last one, read the table.

| Row | What the app saw |
| --- | --- |
| `NOISE` | Nobody transmits, the modem waits for a sync word |
| `+ DATA` | Nobody transmits, the modem takes data: a sync word came in the noise |
| `FRAME` | A transmission, the modem still waits |
| `+ DATA` | A transmission, the modem takes data |

`CHIP` is the squelch of the chip, `SOFT` one made by the app from the same measures and thresholds: open, in
percent of the time. `SOFT` opens the speaker of this page. `NOISE` and `GLITCH`: average / worst. `DBM`: the level
on each row. The limits to open are at the top, `N` for the noise and `G` for the glitches.

Keys: `0` this page, `1` by ear (the speaker always open, UP/DOWN change line), `3` the squelch line after line
with a voice, `2` clear, EXIT quit.

On page `3`, `5 3/3 12 4` is line 5: three times a transmission, the squelch open three times out of the three, a
noise of 12 and 4 glitches.

## The lines

| Line | What is set |
| --- | --- |
| 1 | Nothing: normal reception. The squelch must open here, or the test means nothing |
| 2 | All that `Fusion` sets |
| 3 | The same without `REG_73` = `4682` |
| 4 | The same without any tone |
| 5 | The same at 1200 bauds |
| 6 | The same with the other receive mode, `REG_58` = `33A3` |
| 7 | The same with `REG_58` = `00C1`, as POCSAG RX 1.0 of the UV-K1 |
| 8 | The same with the modem off |
| 9 | The same without the receive order, `REG_59` |
| 10 | Only `REG_73` = `4682` |
| 11 | Only the modem on |
| 12 | As line 2, and the chip read all the time, as the main loop does |
| 13 | As line 2, with tone 1 on: `REG_70` = `80E0`, as `Fusion` had it at first |
| 14 | As line 1, and the chip read all the time |

What makes the difference between two lines that disagree is the cause. If the squelch opens on every line,
the chip is not the cause: look at what the firmware does with it.
