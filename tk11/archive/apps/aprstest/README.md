# APRS Test

Can the data modem of the BK4829 receive APRS on the TK11? **Yes:** this small overlay app decoded
frames on a real radio, sent by another radio nearby. It is a trial, not an APRS app, and it never
transmits.

`Fusion` now has its own receiver, `App/app/aprs.c`, with the settings `2X 73=82` of this app. It receives
on a real radio (2026-12-29), but the squelch stayed closed, so nothing was heard: see [Sound Test](../soundtest/). `Fusion`
also has `REG_70` = `00C3` instead of `80E0`: it receives with both.

| Version | On a real radio |
| --- | --- |
| 0.1 | Transmissions heard, but no sync word with any of its six settings |
| 0.2 | **Frames decoded, their text shown.** Not noted: which settings read them, how many out of how many, weak signals |

## Why

On the UV-K1 the processor samples the received audio to decode APRS. On the TK11 no such input
is known: the official firmware only opens the audio input of the AP8048 to transmit, for its
menus `DENOISE` and `MAGICV`, and it is the microphone.

The radio chip has a modem of its own. The official firmware reads the NOAA SAME alerts with it
(`0xCD42` in 6.00.03), which are audio tones like APRS:

| | Tones | Rate |
| --- | --- | --- |
| NOAA SAME | 1562.5 and 2083.3 Hz | 520.83 bauds |
| APRS | 1200 and 2200 Hz | 1200 bauds |

POCSAG RX 1.0 of the UV-K1 uses this modem too, for another kind of signal, without tones.

## What version 0.2 changes

Others have read APRS with this modem, on radios with a chip of the same family. The settings come
from their measurements, the code is ours:

- [Open-UV5R-Mini, issue 164](https://github.com/MegaTheLEGEND/Open-UV5R-Mini/issues/164), by
  Justin KD8IAY, on a chip that says `0x4829`: up to 9 frames out of 10, with a repair of the
  FX.25 frames that this app does not have. The modem does not follow the clock of the sender, so it must read **two
  samples a bit** (`REG_72` = 24778, sync word `FFFC`), listen for as long as it can (`REG_5D`) and
  let the program keep the sample that makes sense. At one sample a bit, about 2 out of 110.
- The same project found that this chip never found a sync word with `REG_73` = `6681`, and did with
  `4682`. The TK11 has `4691`, as its official firmware: the app tries both.
- [blowfang](https://github.com/baitisj/blowfang/blob/main/docs/k6-aprs-clock.md), by baitisj, on an
  FD6818: `REG_58` = `33A3` at 1200 bauds with the sync word `FEFE` reads clean frames, but not those
  of a radio that boosts the high tones (pre-emphasis).

| Setting | `REG_58` | `REG_72` | Sync word | `REG_73` |
| --- | --- | --- | --- | --- |
| `2X  73=82` | `3FC3` | 2400 bauds | `FFFC` | `4682` |
| `2X  73=91` | `3FC3` | 2400 bauds | `FFFC` | left at `4691` |
| `1X  73=82` | `33A3` | 1200 bauds | `FEFE` | `4682` |
| `1X  73=91` | `33A3` | 1200 bauds | `FEFE` | left at `4691` |

The app puts `REG_73` back when it quits.

## Build and install

```bash
tk11/archive/apps/aprstest/build.sh
```

```bash
tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX build/Apps/APRSTest.app
```

It works with the firmware already in the radio. To remove it: `--remove "APRS Test"`.

## Use

1. Tune the TK11 to a free frequency, in FM, with the squelch at 1 or more, silent when nobody transmits.
2. F then 7, `APRS Test`.
3. Wait ten seconds without transmitting: `SYNC` should go up by itself, on the noise.
4. Send about sixteen APRS frames from another radio, at low power, a few seconds apart.

Each transmission goes to the next setting of the modem. The table counts, for each one:

| Column | Meaning |
| --- | --- |
| SYNC | Sync words followed by data, also in the noise: the modem works |
| TX | Transmissions heard |
| FLAG | Pairs of bytes `7E` in a row: twenty or more per transmission when the bits are right, rare in the noise |
| BAD, OK | Transmissions with a frame whose checksum is wrong, or right |

The last good frame is at the bottom. A frame of more than 160 bytes is not kept. Keys: UP/DOWN stay
on one setting, `0` take them in turn again, `1` speaker, `2` clear, `3` the first bytes of the last
transmission, EXIT quit.

## The other apps that listen

The modem gives bits, not sound, and at 6348 bauds at most: `REG_72` holds the rate times 10.32444
in 16 bits. The documents of the chip stop at 2400. So, for the apps of the UV-K1 that sample the audio:

| App | Signal | With the modem |
| --- | --- | --- |
| APRS | 1200 and 2200 Hz, 1200 bauds | **Yes**, proven here |
| POCSAG RX | FSK, 1200 bauds | Likely: a version of 2026-11-27 (`037d9e86` of the UV-K1 project) read 1428 of 1440 codewords with this modem, on the same chip. The UV-K1 went back to the audio two days later (`39634547`), for a reason that is not noted: try several settings. Without the 512 bauds |
| DSC RX, ATIS RX | 1300 and 2100 Hz, 1200 bauds | **Yes**, with the settings of APRS: `App/apps/dsc_rx.c` |
| Sonde MRZ | FSK, 2400 chips/s | Likely, a rate of the documents. To try |
| Sonde RS41 | FSK, 4800 bauds | Uncertain: twice the rate of the documents. To try |
| Sonde M10, Sonde M20 | about 9600 chips/s | **No**, too fast |
| AIS RX | 9600 bauds | **No**, too fast |
| ACARS RX | AM, 1200 and 2400 Hz, 2400 bauds | No success with the modem in the first TK11 trial. The [TK11 app](../../../../App/apps/acarsrx/) decoded bench signals by sampling REG_62. |
| AF Scope, AF Spectro, Sig Finder, SSTV | the sound itself | **No** |

## Check without a radio

```bash
node tk11/archive/apps/aprstest/check_decoder.js tk11/archive/apps/aprstest/aprstest_app.c
```

Runs the frame decoder of the app, its C turned into JavaScript, on made-up frames and on noise.
It says nothing about the modem itself: only the radio can.

## What the table says

- **OK goes up:** the modem reads APRS. The receiver of the APRS app can be written around it.
- **FLAG goes up, but not OK:** the bits come, with errors: gain, filters or the sender are next.
- **SYNC goes up, but not FLAG:** the modem gives something else than the tones.
- **SYNC stays at 0, even on the noise:** the modem gives nothing at all.
- **TX stays at 0:** the squelch never opened, check the frequency.
