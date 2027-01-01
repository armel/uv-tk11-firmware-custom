# Stats

[Repository activity](https://github.com/armel/uv-tk11-firmware-custom/pulse) ·
[Commit history](https://github.com/armel/uv-tk11-firmware-custom/commits/main/)

# F4HWN firmware port for the Quansheng TK11 using the AP8048 MCU

**F4HWN Edition Fusion v8.0.2 for the TK11 is experimental.** It is made for
radios with a **4.x to 8.x bootloader**. Only 5.x and 6.x have been tried, on one
radio each. See [what has been tested](#checks) for the limits of those results.
Some 4.x radios use [an older update protocol](#4x-bootloaders).

This project brings the [UV-K1 and UV-K5 V3 firmware](https://github.com/armel/uv-k1-k5v3-firmware-custom)
to the TK11. The port uses the TK11's two physical PTT buttons, its BK4829 radio
chip and the 2 MiB flash shared by the firmware, settings and applications.

The UV-K1 and UV-K5 V3 port was a joint effort by [@muzkr](https://github.com/muzkr)
and [@armel](https://github.com/armel). It grew out of the
[F4HWN firmware for the UV-K5 V1](https://github.com/armel/uv-k5-firmware-custom),
a fork of [Egzumer's firmware](https://github.com/egzumer/uv-k5-firmware-custom).
Thank you to [DualTachyon](https://github.com/DualTachyon/uv-k5-firmware)
for releasing the original open-source UV-K5 firmware.

# A note for developers who intend to fork this project

Fusion carries forward the Apache 2.0 license and the original authors' credits.
**Please keep your changes open source.** Sharing code, measurements and test
results helps other radio amateurs reproduce your work and improve it.

Before redistributing a TK11 build, read the [license note](#license) about the
MVSilicon driver library.

> [!WARNING]
> **EN** — This firmware has no brain. Please use yours! You use it at your own
> risk. A failed update can leave your radio unable to start. Keep a copy of the
> original firmware for your TK11 and its bootloader.
>
> **FR** — Ce firmware n'a pas de cerveau. Utilisez le vôtre ! Vous l'utilisez à
> vos risques et périls. Une mise à jour interrompue peut empêcher le poste de
> démarrer. Gardez une copie du firmware d'origine adapté à votre TK11 et à son bootloader.

> [!NOTE]
> **EN** — Use the [dedicated TK11 Fusion driver for CHIRP](#channels-and-settings-with-chirp).
> The UV-K1 driver can recognise the radio but offers incompatible settings.
>
> **FR** — Utilisez le [pilote CHIRP dédié au TK11 Fusion](#channels-and-settings-with-chirp).
> Le pilote de l'UV-K1 peut reconnaître le poste et proposer des réglages incompatibles.

> [!CAUTION]
> **EN** — Once Fusion is running, [back up the calibration data](#calibration-and-backups)
> in UV Studio. Keep a separate backup for each radio.
>
> **FR** — Dès que Fusion fonctionne, [sauvegardez les données de calibration](#calibration-and-backups)
> avec UV Studio. Conservez une sauvegarde distincte pour chaque poste.

# Donations

Thank you to [everyone supporting the F4HWN firmware projects](https://github.com/armel/uv-k1-k5v3-firmware-custom#donations).
Your reports, radio tests and [donations](https://www.paypal.com/paypalme/F4HWN)
help keep this work going. 🙏🏻

## Table of Contents

- [Main features and improvements from F4HWN](#main-features-and-improvements-from-f4hwn)
  - [Multiboot and Multiconfig](#multiboot-and-multiconfig) · [Full Watch](#full-watch)
  - [Overlay applications and APRS](#overlay-applications-and-aprs) · [Decoders](#decoders)
  - [Radio and signal handling](#radio-and-signal-handling) · [Scanning](#scanning)
  - [Audio and transmission controls](#audio-and-transmission-controls) · [RF Log](#rf-log)
  - [Settings and controls](#settings-and-controls) · [Keyboard shortcuts](#keyboard-shortcuts-and-assignable-actions)
- [Main features from Egzumer](#main-features-from-egzumer)
- [Manual](#manual) · [Channels and settings with CHIRP](#channels-and-settings-with-chirp)
- [Radio performance](#radio-performance) · [Transmitting](#transmitting)
- [Compiling and Building from Docker](#compiling-and-building-from-docker)
- [Flashing the Firmware with UV Studio](#flashing-the-firmware-with-uv-studio) · [Calibration and backups](#calibration-and-backups)
- [Flash layout](#flash-layout) · [Checks](#checks)
- [Other sources of information](#other-sources-of-information) · [Credits](#credits) · [License](#license)

## Main features and improvements from F4HWN

### Fusion edition

Fusion is the default edition for the TK11. It includes the following features.

- **PTT1 transmits on VFO A and PTT2 on VFO B**, regardless of the selected line.
- Wide reception from 0.15 to 1300 MHz, with FM, AM and USB (upper sideband).
- FM transmission in two [calibrated bands](#transmitting).
- 1,024 memories per configuration, 24 named scan lists and a mixed list.
- Dual Watch and Full Watch, with up to two additional priority channels.
- Three firmware slots and three independent configurations.
- 29 overlay applications, including Spectrum, Broadcast FM, APRS and RF Log.
- VOX, a 1750 Hz repeater tone, audio profiles and a choice of display fonts.
- [UV Studio](https://armel.github.io/uvstudio/) for the live display, remote
  keypad, RF Log, firmware, applications and backups.

### Multiboot and Multiconfig

The TK11 has three firmware slots in its [2 MiB flash](#flash-layout).
Each slot occupies 192 KiB and holds a firmware image of up to 188 KiB.

| Slot | Contents | Default configuration |
| --- | --- | --- |
| M | Main backup, made automatically after a firmware update over the cable | M |
| 1 | User firmware | 1 |
| 2 | User firmware, sharing space with the original start-up picture | 2 |

On the first start after an update, `Init Main` appears while Fusion makes
the Main backup. Manage the other images in [Firmware Slots](https://armel.github.io/uvstudio/#firmware-slots).

Hold `MENU` while switching on to open the Multiboot selector. Choose a slot
with `UP` or `DOWN`, press `MENU` and confirm with `MENU` again. `EXIT` leaves
the selector unchanged. If the selected image already matches the running
program, the radio restarts with that slot's configuration without copying it.

> [!CAUTION]
> Keep the radio powered on during `Init Main` and slot changes. An interrupted
> copy may require recovery over the programming cable. Using slot 2 can erase
> the original start-up picture. See [flash layout](#flash-layout).

Each configuration holds its own memories, channel names, scan lists, VFOs
and settings. Calibration and the Fusion start-up logo are shared.

- **Channels → SetCfg** applies another configuration immediately. The status
  bar identifies the active bank as `CM`, `C1` or `C2`.
- The choice survives a normal restart. Selecting a slot in Multiboot restores
  its default bank. Updating over the cable returns the radio to M.
- A new bank starts with default settings. The optional `CpyCfg` menu copies the
  active bank over another bank, replacing its contents. It is off by default.
- CHIRP reads and writes the active bank.

### Full Watch

The TK11 has one receiver. Dual Watch alternates between A and B. Full Watch
also checks the two scan-list priority channels, skipping invalid entries,
duplicates and channels already on A or B. Animated arrows show the background
cycle. When a priority channel opens the squelch, Fusion brings it onto a
displayed line.

The `RxMode` labels describe the automatic reply behaviour. In `FULL RX / RESPOND`,
Fusion can reply on the active line. In `MAIN TX / FULL RX`, automatic
transmissions use the main line. **The physical PTT buttons always address the
displayed A and B lines**, including a priority channel brought to the foreground.

### Overlay applications and APRS

Open [Apps in UV Studio](https://armel.github.io/uvstudio/#apps) to install
applications for the TK11. You can also load a local `.app` file from
[build/Apps](#building-overlay-applications). Installing an app again keeps
its settings and menu position.

Press `F` then `7` to open **Apps**. Scroll with `UP` or `DOWN` or type the
number shown beside an app. Press `MENU` to run it, `*` to switch between
size and version, and `EXIT` to leave the menu.

If you switch the radio off inside an app, Fusion reopens it at the next
start. Hold `EXIT` while switching on to return to the main screen. Apps
share the firmware's access to the radio. Install only apps you trust.

| Category | Applications in this repository |
| --- | --- |
| Radio tools | [Broadcast FM](App/apps/fm/), [Spectrum](App/apps/spectrum/), [Spectrum3D](App/apps/spectrum3d/), [Fox Hunt](App/apps/foxhunt/), [Beacon](App/apps/beacon/), [Beam](App/apps/beam/), [ToneCall](App/apps/tonecall/) |
| Digital modes and decoders | [APRS](App/apps/aprs/), [ACARS RX](App/apps/acarsrx/), [ATIS RX](App/apps/atisrx/), [DSC RX](App/apps/atisdscrx/), [POCSAG RX](App/apps/pocsagrx/) |
| Navigation and channels | [GeoNav](App/apps/geonav/), [QR Map](App/apps/qrmap/), [ChannelBook](App/apps/channelbook/) |
| Tools and diagnostics | [Flash Map](App/apps/flashmap/), [RF Log](App/apps/rflog/), [System Info](App/apps/sysinfo/), [Resistor](App/apps/resistor/) |
| Games and demos | [Bad Apple](App/apps/badapple/), [Breakout](App/apps/breakout/), [Cube3D](App/apps/cube3d/), [Minesweeper](App/apps/minesweeper/), [Plasma](App/apps/plasma/), [Rapid Roll](App/apps/rapidroll/), [Snake](App/apps/snake/), [Sokoban](App/apps/sokoban/), [Space Impact](App/apps/spaceimpact/), [Tetris](App/apps/tetris/) |

The 29 apps use 113 of the 129 flash pages available in the 516 KiB pool.
Bad Apple alone uses 47 pages. Each app runs in a 4 KiB RAM overlay.
Larger apps load code in pages and leave their assets in flash.
Shortcuts follow the app when it moves. An unavailable shortcut usually means
the corresponding app is missing.

#### APRS

The [APRS app](App/apps/aprs/README.md) combines RX, TX, messaging, the station
editor and a `WIDE1-1` fill-in digipeater. It uses the BK4829 modem at 1200 baud.
You can pass a received position to GeoNav for distance and bearing. QR Map
expects a different position format that none of the included apps currently sends.

- Open APRS RX to listen and review frames saved in the 8 KiB APRS log.
- Enable `AprsRx` to keep receiving on the main screen. Battery saving pauses
  while background reception is enabled.
- Set `MyCall` to your callsign (up to six letters or digits) before
  transmitting. Set the SSID separately in the APRS profile.
- `AprsAk` enables automatic message acknowledgements. With `AprsBn` enabled,
  **the radio continues transmitting beacons after you close the app**.

Reception and transmission have both worked on a TK11. Two TK11s can read each
other from Fusion v8.0.2 with APRS 0.6. Up to v8.0.1 a TK11 sent its frames 2 to
3.5 % too fast. The sender needs both updates. Background reception can still
miss frames. A fixed FM channel without a receive tone or code lets
the modem keep listening across short squelch closures. A very weak station
may require squelch 0 to be audible. The modem can still decode a frame with
the speaker muted.

#### Decoders

| App | How to use it | TK11 test status |
| --- | --- | --- |
| ACARS RX | Leave the VFO in AM. The TK11 app temporarily uses the wide FM filter and samples signal level directly. `EXIT` restores the VFO. | Decoded Flipper Zero test signals at 433.650 MHz. Reception from aircraft remains unverified. |
| ATIS RX | Tune the marine VHF channel in FM. The app reads the vessel identifier at the end of a transmission. | Decoded test calls on a TK11. |
| DSC RX | Tune channel 70 at 156.525 MHz in FM. | Decoded test calls on a TK11. |
| POCSAG RX | Tune in wide FM. The TK11 adapter supports 1200 baud only. | Frames have been received on a TK11. The latest timing changes still need a hardware check. |

POCSAG, ATIS and DSC use the radio modem. Background APRS pauses while
these apps run. The [TK11 ACARS decoder](App/apps/acarsrx/README.md) instead
samples the upper byte of BK4829 register `0x62` at 12 kHz.

#### Compatibility with UV-K1 apps

Use the TK11 builds of ACARS RX, Flash Map and System Info. Some UV-K1 apps
use hardware registers or firmware services that the TK11 does not provide.
The ability to open an app does not establish that it can receive a signal.

In particular, no general source of demodulated RX audio has been verified
on the AP8048. The UV-K1 Sonde, M10, M20, MRZ and RS41 apps cannot decode
live telemetry here. The modem adapters for the supported decoders supply
protocol-specific bits. They cannot provide an audio stream to other apps.

### Radio and signal handling

- The TK11 uses the BK4829 for reception. A second chip supplies the local
  oscillator below 18 MHz and from 580 MHz up to 760 MHz. Reception is direct
  again at 760 MHz. The keypad accepts frequencies throughout the 630–840 MHz range.
- Fusion reads the original per-band squelch thresholds when available and
  falls back to generic values. See the [factory data map](tk11/docs/tk11-factory-data.md#use-in-this-port).
- Each channel has its own TX lock, shift, bandwidth, CTCSS or DCS and power
  settings. `SetNFM` selects 12.5 or 6.25 kHz narrow FM.
- `F Lock` selects a frequency plan. See [Transmitting](#transmitting)
  for the limits that apply to every plan.

### Spectrum analyzer

Install [Spectrum](App/apps/spectrum/) and press `F` then `5`. The app combines
a spectrum sweep, peak hold, channel labels and a fixed-frequency RSSI meter.
It uses the same frequency conversion as the VFO. [Spectrum3D](App/apps/spectrum3d/)
is a separate app.

Broadcast FM also runs as an overlay. Install [Broadcast FM](App/apps/fm/)
for the FM receiver and its 48 presets. Both shortcuts require their apps.

### Scanning

Fusion supports 24 named lists, `ALL` and `MIX`. Assign a memory to a numbered
list, to `ALL` or to `OFF`. The `ALL` scan skips memories marked `OFF`.
`MIX` combines a selection of named lists.

| While scanning | Action |
| --- | --- |
| `00` | Scan all enabled channels |
| `01` to `24` | Select a named list. An empty list advances to the next valid one. |
| `25` | Recall the saved mix |
| `F` then `UP` or `DOWN` | Move between valid lists |
| Hold `MENU` | Exclude the current entry |

The scan display shows progress, signal strength and detected CTCSS or DCS.
`SetScn` controls the scan mode and `ScnRev` controls when scanning resumes.

### User interface

- **Display → SetFnt** offers 12 combinations. Choose Normal, Caps or Block
  text with Terminus, Alt, 7 Segment or Original frequency digits. Preview with
  `UP` and `DOWN`. `MENU` saves the choice in the current bank and `EXIT`
  cancels. The default is Normal / Terminus.
- **Display → SysInf** shows firmware, battery and memory information.
  The CODE and WIKI QR codes point to the [TK11 repository](https://github.com/armel/uv-tk11-firmware-custom)
  and its [wiki](https://github.com/armel/uv-tk11-firmware-custom/wiki).
- The [System Info app](App/apps/sysinfo/README.md) adds AP8048 information,
  uptime, channel counts and a breakdown by band. Keys `1` to `8` jump between
  pages. Keys `7` and `8` show the same project QR codes as `SysInf`.
- [Flash Map](App/apps/flashmap/README.md) shows the physical flash layout,
  the active slot and the configuration bank. Press `MENU` to inspect a region
  and `*` to switch between hexadecimal and text.

The keypad lights follow the screen backlight. The green LED doubles as the
sleep indicator. Fusion dims the backlight in software and holds it at full
brightness during long slot and configuration operations.

### Audio and transmission controls

**PTT1 selects A. PTT2 selects B.** The chosen line supplies the transmit
frequency, repeater shift, power, tones and locks. If it cannot transmit,
the radio shows the [reason](#transmitting) and stays in receive. It never
falls back to the other line.

| Mode | Behaviour |
| --- | --- |
| Classic | Hold the chosen PTT to transmit. Pressing the second button during a transmission cannot change its frequency. |
| OnePush | Press once to start and press either PTT again to stop. |
| Single VFO | The display switches to the transmitting line, then returns to the selected line. |
| Dual Watch or Full Watch | After transmission, the radio listens on the keyed line for a reply before resuming the watch cycle. |
| Cross-band | The configured receive line stays in use. Combined with Dual Watch or Full Watch, the radio returns to the main line. |

For a **1750 Hz repeater tone**, hold either PTT and press `SIDE2`. You can
also assign `1750Hz` to a key. A short press sends one second of tone. A long
press sends it until release or timeout. `D ST` controls the audible sidetone.

For **VOX**, choose **Radio → VOX**. Level 1 is the most sensitive and level 10
requires the loudest voice. VOX is off by default. Hold `7` to toggle it.
The status line shows `VX` when it is on.

To adjust VOX, return to its menu with the saved level selected. Speak and
compare `Peak`, the microphone peak over 100 ms, with `Trig`, the current
threshold. This screen lets you check the level without triggering VOX.
**Audio → Mic** adjusts microphone gain for both VOX and PTT.

After leaving the menu, allow 800 ms of quiet for the noise measurement.
VOX starts after five consecutive 10 ms readings above the threshold and
stops after one second below the release level. PTT can take over a VOX
transmission. After a timeout, VOX waits for silence before starting again.
Battery saving pauses while VOX is active. Missing or inconsistent factory
thresholds make the menu show `N/A`.

### Fox Hunt and Beacon

[Fox Hunt](App/apps/foxhunt/) shows signal strength, peaks and a scrolling
history. Adjust attenuation with the arrow keys and press `MENU` to reset
the peak and minimum readings.

[Beacon](App/apps/beacon/) sends a repeating CW identifier with configurable
transmit and idle periods. It opens in `READY`. `MENU` starts the cycle.
The app has its own power setting. Beacon, Beam and ToneCall have only been
tested in simulation on this port.

### RF Log

Enable **Radio → RfLog** to record receptions and transmissions. Recording is
off by default. Each configuration has its own switch and all three share a
32 KiB history. The [RF Log app](App/apps/rflog/README.md) and
[UV Studio](https://armel.github.io/uvstudio/#rf-log) show up to 512 recent
entries. Channel names come from the bank that recorded the entry.

| In RF Log | Action |
| --- | --- |
| `UP` / `DOWN` | Scroll through entries |
| `F` then `UP` / `DOWN` | Jump to the first or last row |
| `*` | Cycle through duration, signal strength or power, and minimum battery voltage |
| `MENU` | Filter by ALL, RX or TX |
| Hold `MENU` twice | Confirm deletion of the shared history |

The `RF LOG` key action opens the app. It does not enable recording. You can
still review and clear the history with `RfLog` off.

### Connectivity and data transfer

Connect a **USB-to-serial programming cable** to the TK11. The serial link
serves [UV Studio](https://armel.github.io/uvstudio/), K5Viewer and CHIRP.
Use one application at a time and disconnect it before opening the next one.

- [Live Viewer](https://armel.github.io/uvstudio/#live) mirrors the 128 × 64
  screen, captures screenshots and supports remote keypad control.
- [RF Log](https://armel.github.io/uvstudio/#rf-log) displays activity and
  supports CSV export.
- [Boot Logo](https://armel.github.io/uvstudio/#boot-logo) manages the Fusion
  start-up image.

The TK11 port omits native USB, AirCopy, voice prompts, NOAA and DTMF calling.
The available apps and hardware interfaces differ from the UV-K1 and UV-K10 Pro.

### Settings and controls

| Menu | Useful settings |
| --- | --- |
| Channels | `SetCfg` selects the active bank. `TXLock` controls the channel's frequency-plan check. |
| Scan | `SetScn` sets the scan mode. Priority channels also feed Full Watch. |
| Keys | `SetPTT` selects Classic or OnePush. `SetLck` chooses what the keypad lock covers. |
| Display | `SetFnt`, `SetCtr`, `SetInv`, `SetMet` and `SetGUI` control fonts, contrast, inversion, meter style and the VFO layout. |
| Timers | `TxTOut` limits transmission time. `SetTOT` and `SetEOT` configure alerts. `SetTmr` shows RX and TX timers. |
| Audio | `SetVol`, `SetRxA` and `SetRxG` control volume, receive audio profile and noise gate. |
| Radio | `RxMode`, `VOX`, `MyCall`, `AprsRx`, `AprsAk`, `AprsBn` and `RfLog` |

### Keyboard shortcuts and assignable actions

On the TK11, the left and right arrows take the place of `UP` and `DOWN`.
`SetNav` controls their direction. A shortcut written `F` then `7` means two
successive key presses.

| From the main screen | Action |
| --- | --- |
| `BAND` or `F` then `1` | Change frequency band in VFO mode |
| `A/B` or `F` then `2` | Select the main line |
| `V/M` or `F` then `3` | Switch between frequency and memory modes |
| `F` then `0`, or hold `0` | Open Broadcast FM |
| `F` then `5` | Open Spectrum |
| Hold `5` | Change scan-list assignment |
| `F` then `6` | Change output power |
| `F` then `7` | Open Apps |
| Hold `7` | Toggle VOX |
| `F` then `8` / `9` | Override / restore the backlight setting |
| `F` then `UP` / `DOWN` | Raise / lower the squelch outside a scan |
| `F` then `SIDE1` / `SIDE2` | Increase / decrease the tuning step |

The two side keys have short- and long-press actions. A long press on `MENU`
is also assignable. Available actions include bandwidth, mute, RX audio
profile, 1750 Hz, VOX and shortcuts to installed apps.

### Reliability and optimization

Fusion checks the TK11 image header and flash layout before a slot change.
It records frequent VFO and settings changes in a journal to reduce erases.
See [Settings storage](#settings-storage) for compatibility with older builds.

Manual PTT is inhibited during serial configuration and for about 200 ms
after a burst of serial traffic. Release the button after communication ends
before pressing it again. A steady low level on the cable can still look
like a button press. See the [PTT checks](tk11/docs/tk11-transmit.md#ptt-and-the-serial-port).

## Main features from Egzumer

Fusion carries forward work by Egzumer, OneOfEleven and other UV-K5
contributors, including the following features.

- Frequency and channel scanning, scan-list shortcuts and configurable resume behaviour.
- Channel-name editing and combined channel-name and frequency display.
- CTCSS and DCS search, a signal-strength meter and a microphone level bar.
- Upper-sideband reception, additional tuning steps and configurable key actions.
- Backlight dimming, battery voltage calibration and a choice of voltage or percentage.

## Manual

The [keyboard shortcuts](#keyboard-shortcuts-and-assignable-actions) and
[settings table](#settings-and-controls) cover everyday operation. In memory
mode, digits select a channel. Press `V/M` to switch to frequency mode before
entering a frequency such as `145500` for 145.500 MHz.

| Hold while switching on | Function |
| --- | --- |
| `MENU` | Multiboot selector |
| Upper side key | Hidden menus |
| `SetKey` assignment | RescueOps. If `SetKey` is `MENU`, use the lower side key instead. |
| `EXIT` | Skip automatic app restart |

### Channels and settings with CHIRP

Use `f4hwn.chirp.tk11.v8.0.0.py`, attached to the
[v8.0.0 release](https://github.com/armel/uv-tk11-firmware-custom/releases/tag/v8.0.0).
Select **Help → Developer Mode**, then **File → Load Module**. With the radio
running Fusion normally, choose **Quansheng → TK11 (F4HWN Fusion)**.

Download a copy before making changes. The image contains the 1,024 memories,
VFOs and settings of the active bank. Calibration stays on the radio. Use the
current TK11 driver for frequencies between 630 and 840 MHz. Older copies can
reject them before upload.

## Radio performance

The tuning range describes the frequencies you can enter. Sensitivity and
image rejection have yet to be measured across that range. The
[UHF conversion plan](tk11/docs/tk11-factory-data.md#uhf-reception) has been
checked in simulation. The S-meter uses default calibration.

`BatTyp` offers a single `2500 TK11` profile for the 7.4 V, 2500 mAh pack.
The percentage is an estimate based on a typical discharge curve. `BatCal`
corrects the voltage display. Fusion reports low battery below 6.80 V and
stops transmission before going to sleep below 6.40 V.

### Transmitting

Fusion allows transmission on **FM only**, from 136 MHz to below 174 MHz and
from 400 MHz to below 470 MHz. The check uses the actual transmit frequency,
including the repeater offset. The radio requires valid factory calibration
for the band and limits power to the factory maximum for that frequency.

- `F Lock` selects a plan. The default opens 137–174 and 400–470 MHz, with
  both upper limits excluded.
- Turning `TXLock` off for a channel bypasses the selected plan for that channel.
  The calibrated bands and FM requirement still apply.
- `TxTOut` limits a transmission to between 30 seconds and 15 minutes. The
  default is one minute. **The timeout does not stop transmitting overlay apps.**

The `Power` menu and `F` then `6` select the output level. `SetPwr` defines the
User level. These approximate measurements come from one TK11.

| Level | Nominal setting | Measured output |
| --- | --- | --- |
| Low 1 to Low 4 | Below 20 mW, 125 mW, 250 mW, 500 mW | Increasing steps on both bands. Low 4 gave about 0.5 W at 433.5 MHz. |
| Low 5 | 1 W | 0.8 W at 145.5 MHz and 1 W at 433.5 MHz |
| Mid | 4 W | About 4 W on both test frequencies |
| High | 7 W | 6.5 W at 145.5 MHz and 6 W at 433.5 MHz |

Microphone audio has been checked by ear. Spectral purity, deviation and
sustained operation at high power have yet to be measured. See the
[TK11 transmission notes](tk11/docs/tk11-transmit.md#how-this-port-transmits)
for the calibration and power measurements.

| Display | Why the radio refused to transmit |
| --- | --- |
| `TX BAND` | The transmit frequency lies outside the two calibrated bands. |
| `TX CALIB` | Factory calibration for the band is missing or invalid. |
| `TX F LOCK` | The selected plan excludes this frequency and `TXLock` is on. |
| `TX CABLE` | Serial configuration is active. Wait for the six-second timeout and release PTT before trying again. |
| `TX NOT FM` | The requested line uses a receive-only modulation. |
| `TX DISABLE` | The firmware was built for receive-only operation. |

## Compiling and Building from Docker

### Prerequisites

Use Docker and a Bash shell from the root of this repository. The build
scripts share the `uvk1-uvk5v3` Docker image with the UV-K1 and UV-K10 Pro
projects and create it on first use.

### Usage

`Fusion` is the default preset. You can omit its name.

```bash
./compile-firmware.sh Fusion
```

The script configures a fresh CMake build, checks the image header and reports
flash and RAM use. The firmware goes to **`build/Fusion/f4hwn.fusion.bin`**.
The same directory contains the `.elf`, `.hex` and `.map` files.

The TK11 firmware image includes its fonts, icons, labels and QR codes.
There is no separate asset pack. The linker limits the image to 188 KiB
and the firmware's RAM budget to 32 KiB.

### Passing Additional CMake Options

See [CMakePresets.json](CMakePresets.json) for the preset options. For example,
these commands build a receive-only Fusion image or enable `CpyCfg`.

```bash
./compile-firmware.sh Fusion -DENABLE_RX_ONLY=ON
./compile-firmware.sh Fusion -DENABLE_FEAT_F4HWN_CPY_CFG=ON
```

Each command replaces the previous Fusion build in the same directory.

### Building overlay applications

The [app sources and assets](App/apps/) are included in this repository.
The build script accepts one or more folder names. With no arguments or with
`All` it builds all 29 applications.

```bash
./compile-app.sh
./compile-app.sh fm spectrum
./compile-app.sh aprs pocsagrx acarsrx atisrx atisdscrx
./compile-app.sh flashmap rflog sysinfo
```

The resulting `.app` files are in `build/Apps/`. Install them separately
through [UV Studio](https://armel.github.io/uvstudio/#apps). For example,
`fm` produces `BroadcastFM.app` and `atisdscrx` produces `DSCRX.app`.

## Flashing the Firmware with UV Studio

[UV Studio](https://armel.github.io/uvstudio/#flash) handles firmware updates
for every TK11 bootloader listed above. **Use the TK11 image.** The UV-K1 and
UV-K10 Pro builds have the same filename and are incompatible with the TK11.

### 4.x bootloaders

The 4.00.03 bootloader speaks an older update protocol, which
[@troilus](https://github.com/armel/uv-tk11-firmware-custom/issues/1) described after
flashing Fusion v8.0.0 with it. UV Studio and `flash.py` ask a 4.x bootloader in both
ways before they write anything, and stop if none is answered. This has only been tried
on a simulated radio so far. Reports are welcome, with the version of the bootloader.

The factory restore of UV Studio does not write its original firmware to these radios:
it was never tried on them. Keep the official file made for yours.

## Calibration and backups

Use UV Studio while the radio is running Fusion in normal mode. Keep the
backup files private and label them with the radio they came from.

| UV Studio tool | What it covers on the TK11 |
| --- | --- |
| [Dump Calibration](https://armel.github.io/uvstudio/#dump-calib) | Saves `tk11-calibration.dat` with Fusion's 512 calibration bytes and a copy of the original settings, band plan and calibration from `0x090000` to `0x0A0FFF`. |
| [Restore Calibration](https://armel.github.io/uvstudio/#restore-calib) | Restores only the 512 bytes used by Fusion. The original factory data stays untouched. |
| [Dump Flash](https://armel.github.io/uvstudio/#dump-flash) | Saves the whole 2 MiB flash, including the original 999 channels, bootloader and settings. Full flash restoration is unavailable on the TK11. |

The [factory data notes](tk11/docs/tk11-factory-data.md) describe the
calibration area. The original channel records start at `0x080000` and
are outside the calibration backup.

## Flash layout

Fusion uses **layout 2**. The TK11 stores the running program, slots,
configurations, apps and factory data in the same flash. UV Studio checks
the layout before managing slots and apps. The
[layout header](App/driver/flash_layout.h) defines the addresses, and
[Flash Map](App/apps/flashmap/) lets you inspect them on the radio.

> [!CAUTION]
> Older development builds used different addresses. When installing an
> app or writing a slot, UV Studio can clear incompatible data automatically
> and restart the radio. Keep a backup first. Configuration M is preserved,
> but old user slots, other configurations and apps may be lost.
> The original start-up picture at `0x156000` occupies part of slot 2.

<details>
<summary>TK11 flash regions and capacities</summary>

| Addresses | Use | Size |
| --- | --- | --- |
| `0x000000`–`0x007FFF` | Bootloader | 32 KiB |
| `0x008000`–`0x036FFF` | Running firmware | 188 KiB |
| `0x037000`–`0x07FFFF` | Unused space erased during firmware updates | 292 KiB |
| `0x080000`–`0x0A0FFF` | Original channels, settings and calibration | 132 KiB |
| `0x0A1000`–`0x0AFFFF` | Reserved beside the factory data | 60 KiB |
| `0x0B0000`–`0x0B0FFF` | Settings directory | 4 KiB |
| `0x0B1000`–`0x0B2FFF` | Fusion calibration and logo | 8 KiB |
| `0x0B3000`–`0x0B4FFF` | Active firmware slot and configuration | 8 KiB |
| `0x0B5000`–`0x0BCFFF` | Shared RF Log | 32 KiB |
| `0x0BD000`–`0x0BEFFF` | APRS log | 8 KiB |
| `0x0BF000`–`0x0BFFFF` | Reserved transaction workspace | 4 KiB |
| `0x0C0000`–`0x0C4FFF` | Free | 20 KiB |
| `0x0C5000`–`0x0C8FFF` | Original sound | 16 KiB |
| `0x0C9000`–`0x158FFF` | Firmware slots M, 1 and 2 | 3 × 192 KiB |
| `0x159000`–`0x179FFF` | Configuration banks M, 1 and 2 | 3 × 44 KiB |
| `0x17A000`–`0x1FAFFF` | Overlay app pool | 129 × 4 KiB |
| `0x1FB000`–`0x1FBFFF` | App restart journal | 4 KiB |
| `0x1FC000`–`0x1FFFFF` | Other firmware settings and bootloader data | 16 KiB |

Each firmware slot has a 4 KiB header followed by up to 188 KiB of code
and assets. The bootloader erases `0x008000` through `0x07FFFF` at the start
of every update, regardless of image size.

</details>

### Settings storage

On first start, Fusion reserves 14 sectors of 4 KiB. If another build has
occupied their intended locations, some sectors can temporarily live in the
app pool. Fusion copies and verifies each sector before releasing its old
location. `NO FLASH SPACE` means changes cannot survive a restart.

The VFO and settings sectors each contain 512 bytes of data followed by
a log. A change appends a record instead of erasing a sector on every key
press. Fusion verifies pending records before committing them. Power loss
can still interrupt an erase or lose the latest edit.

Earlier development builds may read only the last complete sector rewrite
or start with blank settings after a layout change. Keep a CHIRP image
of each bank you want to retain.

## Checks

Hardware testing has covered two TK11 radios, one with a 5.x bootloader
and one with a 6.x bootloader. Results below span several builds. Earlier
Multiboot tests used a different layout, so they do not establish full
hardware coverage of layout 2.

| Area | Evidence and limits |
| --- | --- |
| Firmware and storage | Bootloaders 5.x and 6.x have run Fusion and Multiboot. The 6.x radio was also used for factory backup, full flash reads, memory mapping and CHIRP. Power interruptions were simulated. |
| Receiver | Factory squelch and band switching have run on both radios. The UHF converter still needs sensitivity and image-rejection measurements. |
| Transmission | FM, microphone audio, VOX and the 1750 Hz tone worked on hardware. The [dual PTT scenarios](tk11/archive/tests/) check tuning, the TX indicator, return to receive, OnePush and refusals in simulation. |
| Applications | All 29 apps have been exercised in the simulator. The [decoder table](#decoders) distinguishes bench signals from live reception. |
| Backlight and keypad | Key lighting and the sleep LED worked on hardware. Compensation for brief flash writes was tested in simulation. |

The [test archive](tk11/archive/README.md) records the hardware observations,
simulator coverage and limitations. The simulator checks register writes and
radio state. It cannot measure RF performance or audio quality.

## Other sources of information

- [TK11 teardown and hardware research](https://github.com/armel/tk11-teardown)
- [TK11 memory map](https://armel.github.io/flash-map/index.html?model=tk11)
- [Factory data map](tk11/docs/tk11-factory-data.md) and [transmit measurements](tk11/docs/tk11-transmit.md)
- [Overlay application interface](App/apps/app_overlay.h) and [application sources](App/apps/)
- [F4HWN for the UV-K1 and UV-K5 V3](https://github.com/armel/uv-k1-k5v3-firmware-custom)
- [F4HWN for the UV-K10 Pro](https://github.com/armel/uv-k10pro-firmware-custom)

## Credits

Thanks to everyone who shared code, radio measurements, test signals and
reports from radios with a 5.x and a 6.x bootloader.

- [DualTachyon](https://github.com/DualTachyon), [OneOfEleven](https://github.com/OneOfEleven)
  and [Egzumer](https://github.com/egzumer) for the UV-K5 work behind Fusion.
- [Muzkr](https://github.com/muzkr) and [Armel F4HWN](https://github.com/armel)
  for the UV-K1 and UV-K5 V3 port.
- [Mikhail, @fagci](https://github.com/fagci/tk11-fw) for the spectrum analyzer
  and TK11 research, and [@Daniel-Mor](https://github.com/Daniel-Mor) for his
  [work on the 5.x bootloader](https://github.com/fagci/tk11-fw/issues/2).
- [@troilus](https://github.com/troilus) for the update protocol of the 4.00.03 bootloader.
- Quansheng for technical information on the TK11.


## License

Copyright 2023 [Dual Tachyon](https://github.com/DualTachyon) and subsequent
contributors. Fusion is distributed under the [Apache License, Version 2.0](LICENSE).
See [NOTICE](NOTICE) for attribution and third-party components.

> [!IMPORTANT]
> The redistribution terms for MVSilicon's binary library
> [`Drivers/AP8048_Driver/driver.a`](Drivers/AP8048_Driver/driver.a) remain
> unconfirmed. Clarify them with MVSilicon before publishing the sources
> or a firmware image containing this library.
