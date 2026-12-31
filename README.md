# F4HWN Fusion for the Quansheng TK11 (experimental)

Port of F4HWN Edition Fusion v8.0.0 (UV-K1 / UV-K5 V3) to the TK11, for radios
with a **5.x or 6.x bootloader**.

> **This firmware has only run on two real radios so far**, and only part of it was
> tried there (see *Checks*). Keep the official firmware at hand, and back up the
> factory data as soon as this one runs (see *Back up the factory data*).

## Build

As for the UV-K1 and the UV-K10 Pro, with the same `uvk1-uvk5v3` Docker image:

```bash
./compile-firmware.sh Fusion
```

It creates `build/Fusion/f4hwn.fusion.bin`. The presets are in
`CMakePresets.json`, with the options of the UV-K1: `Fusion`, which [transmits](#transmitting) within limits,
and `Custom`, which only receives. An option can also be changed on the command
line, for example `-DENABLE_SPECTRUM=OFF`. Turning on one that is not ported stops the build and
says so. The build also fails if the header the bootloader reads is not as expected
(`cmake/check_image.py`).

The image can take up to 188 KB. It carries its fonts, icons and texts: unlike on the UV-K1, there is no asset
pack beside it.

The file has the same name as for the other radios: `flash.py` refuses their images, but
do not give this one to the tools of the other radios.

## Flash

```bash
./tk11/flash/flash-firmware.sh Fusion
```

Then switch the radio on with PTT held. The script takes the image of that preset and the
serial port of the cable; with several ports, choose one with `-p /dev/cu.usbserial-XXXX`. The
first time, it installs what it needs in `tk11/flash/.venv` (Python 3.10 or later).

The command is the same for all radios: `flash.py`, which does the work, reads the version of
the bootloader, then sends the image as it is to a 6.x one, or encrypted to a 5.x one. The chip
of the 5.x radios decrypts the program as it reads it, and a plain image leaves them on a black
screen. For the same reason, never copy a 6.x bootloader into them.

A build of Fusion says which [flash layout](#flash-layout) it uses. `flash.py` and the slot tool refuse one with
another layout than this version of the project: it would take the slots, configs and apps for something else.
With a 6.x bootloader, `--raw` sends it all the same.

If an answer of the radio gets lost, the writing starts again from the first block, three times
at most. The bootloader is never written: a radio that was interrupted can always be flashed again.

To go back to the official firmware, give its `.bin` file in place of the preset. The one of the
other bootloader is refused. Keep that file at hand before any attempt.

To read the version of the bootloader first, without sending anything to the radio:

```bash
tk11/flash/.venv/bin/python tk11/tools/boot_version.py -p /dev/cu.usbserial-XXXX
```

`tk11/tools/boot_connect.py`, with the same option, also checks that the bootloader hears
the computer: it asks for a connection and sends no firmware.

## Back up the factory data

The settings, the band plan and the factory calibration of the original firmware
stay in the flash memory (`0x090000` to `0x0A0FFF`). To save them to a file,
switch the radio on normally, with this firmware on it, then:

```bash
tk11/flash/.venv/bin/python tk11/tools/backup_factory.py -p /dev/cu.usbserial-XXXX
```

It takes about a minute and creates `tk11/archive/dumps/tk11-factory-<date>.bin`.
Nothing is written to the radio: the serial command behind it (`0x0738`) only reads. There is no tool
to write the file back. What the area contains is described in
[tk11/docs/tk11-factory-data.md](tk11/docs/tk11-factory-data.md).

The 999 channels of the original firmware are not in that file: they start at
`0x080000`. The copy of the whole flash, below, has everything.

## See what the memories hold

How much flash is blank, and how much RAM really works, is only known from the
radio itself. Switch it on normally, with this firmware on it, then:

```bash
tk11/flash/.venv/bin/python tk11/tools/memory_map.py -p /dev/cu.usbserial-XXXX
```

It takes under a minute and prints a map, without any content. The flash is only
read. The RAM above the one this firmware uses is tested word by word: each word is
changed and put back at once, with interrupts masked. If the radio freezes there,
the tool says at which address; switch the radio off and on again.
`--flash-only` leaves the RAM alone.

To save the screen of the radio through the cable, overlay apps included (it only reads):

```bash
tk11/flash/.venv/bin/python tk11/tools/screen.py -p /dev/cu.usbserial-XXXX
```

To check the blank sectors on the computer instead of trusting the radio's own
count, copy the whole flash. It takes about a quarter of an hour, creates
`tk11/archive/dumps/tk11-flash-<date>.bin` and only reads:

```bash
tk11/flash/.venv/bin/python tk11/tools/dump_flash.py -p /dev/cu.usbserial-XXXX
```

The file holds the bootloader, the channels and the settings: do not publish it.

On the one radio measured so far, all 128 KB of RAM work, and 1252 KB are blank
between `0x0B0000` and `0x1FBFFF`, confirmed byte by byte with a copy. The
original firmware has a sound (`0x0C5000`) and its logo (`0x156000`) in there;
without the logo (see below), 1256 KB. The linker script still limits the RAM to 32 KB.

## Free an isolated sector

The original firmware left its start-up logo at `0x156000`, alone in the middle of
the free room. This saves the sector to `tk11/archive/dumps/`, asks for a confirmation,
then erases it:

```bash
tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p /dev/cu.usbserial-XXXX 0x156000
```

To put it back, for example before going back to the original firmware:

```bash
tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p /dev/cu.usbserial-XXXX 0x156000 --restore tk11/archive/dumps/tk11-sector-156000-<date>.bin
```

What the original firmware does without its logo was not tried. The other sector is `0x0A2000`, which holds 77 bytes
of unknown use.

### After another flash layout

The zones of the slots, configs and apps moved while this port was being written, before any release. On a radio that
had an earlier build, what it left is in the way. UV Studio clears it by itself, without a question, the next time a
slot is written or an app is installed, and restarts the radio, which then makes slot M and brings its settings to their
place. The channels and settings of config M are kept, those of the other configs are not.

Without UV Studio, `free_sector.py --all` does the same: it lists what is in the way, asks, saves it to
`tk11/archive/dumps/`, then erases it. Then switch the radio off and on, and install the slots and the apps again.

```bash
tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p /dev/cu.usbserial-XXXX --all
```

`--no-copy` skips the copy. The logo of the original firmware, in the place of slot 2, goes too: it is always saved in a
file of its own, which `--restore` can put back (see above). Fusion itself erases nothing on its own, and
`install_app.py` refuses to remove or replace an app from before: its list of pages now points to something else.

The serial commands behind the tool (`0x073A` and `0x073C`) refuse any sector outside the zones of Fusion but
`0x0A2000`, and any that holds its settings, or a slot or config in use.

## Slots: several firmwares in the radio

The radio holds up to three firmwares: slot M, the one that was flashed over the
cable, and slots 1 and 2. The UV-K1 has five, of 128 KB: here they are fewer and larger, 192 KB each. It works on real radios with a 6.x and a 5.x bootloader (see Checks).

**The first start** after each update over the cable shows `Init Main` while the radio copies the
program into slot M. Leave it on until the main screen appears.

**Put a firmware in a slot**, with the radio switched on normally. Nothing changes in the one that
runs. The tool finds the port alone; `-p` chooses one:

```bash
tk11/flash/.venv/bin/python tk11/tools/slots.py --install 1 build/Fusion/f4hwn.fusion.bin
```

Without any option, it shows the slots and the config in use. `--empty 1` empties a slot, unless it is the one that runs, and
`--name` changes the name that the radio shows.

**Start a slot**: switch the radio off, hold MENU while switching it on, choose with UP and DOWN,
press MENU, then MENU again to confirm. The radio copies the slot over the running program, shows
the progress, and restarts. When the slot holds the very program that runs, there is nothing to copy: it
restarts at once, with the config of that slot. EXIT leaves the list without changing anything.

- The files are the same for all radios: with a 5.x bootloader, the radio encrypts the program itself.
- **Do not switch off during the copy.** If the power fails, the radio does not start any more: hold PTT
  while switching it on, and flash it again over the cable. Channels, settings and slots are not lost.
- Only a program for the TK11 can go in a slot: those of the UV-K1 are refused. One without multiboot
  is refused too, because only the cable would bring another one back; `--one-way` accepts it.
- On a radio that still has the logo of the original firmware, slot 2 is refused until its sector is free
  (see above).

## Configs: several sets of channels and settings

There are three as well: config M and configs 1 and 2, each with its own 1024 channels, lists, VFOs and
settings. The calibration and the start-up logo are shared.

- A slot starts with the config of the same number. A config that was never used starts with the
  values of a reset.
- In the menu *Channels*, **SetCfg** changes the config at once, without a restart. The top of the screen
  shows `CM`, `C1`... Builds with `-DENABLE_FEAT_F4HWN_CPY_CFG=ON` also offer **CpyCfg** to copy
  the active config to another bank.
- In Fusion, open **Display → SetFnt** and use UP and DOWN to preview the 12 combinations of
  text (Normal, Caps or Block) and frequency digits (Terminus, Alt, 7 Segment or Original).
  MENU saves the choice for the current config. EXIT cancels it. The default is Normal / Terminus.
- `slots.py --reset-config 1` makes a config blank again.
- CHIRP reads and writes the config in use.

An update over the cable always comes back to config M.

## Overlay apps

Build the apps here with the same Docker image as the firmware. All sources,
assets and the packer are in [App/apps](App/apps/). No other checkout is needed.
The apps use the UV-K1 Fusion v8.0.0 format and come from revision `257fa763`.
The original app notes refer to UV-K1 hardware and test fixtures. The TK11
tests are in [tk11/archive/tests](tk11/archive/tests/).

```bash
./compile-app.sh                # 29 apps for the default Fusion preset
./compile-app.sh aprs pocsagrx  # or choose one or more by folder name
./compile-app.sh fm spectrum    # just BroadcastFM.app and Spectrum.app
./compile-app.sh flashmap rflog sysinfo
```

The output goes to `build/Apps/`. `./compile-app.sh All` selects the same apps
as a build without arguments. The script works in a temporary directory.
The single [APRS](App/apps/aprs/) target includes RX, TX, messages, the editor
and the digipeater. Its only output is `APRS.app`.

**Install them.** The 29 apps together take 113 pages of 4 KB, 47 of them for Bad Apple.
The TK11 has 129 pages, so they all fit. Switch the radio on normally
and install the files you want from the main screen.

```bash
tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX build/Apps/POCSAGRX.app
tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX build/Apps/FlashMap.app build/Apps/RFLog.app build/Apps/SystemInfo.app
```

Without any app, it lists what is installed. To remove some:

```bash
tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX --remove "POCSAG RX"
```

On the radio, F then 7 opens the Apps menu, MENU starts the app, EXIT leaves it. Installing an
app again replaces it, and keeps its settings and its place in the menu.

Fusion reads the shortcuts in the installed app headers. They follow the app
when it moves to another slot. A missing app leaves its shortcut unavailable.

| From the main screen | Install | Shortcut |
| --- | --- | --- |
| Broadcast FM | `BroadcastFM.app` | F then 0, or hold 0. A short press on 0 still enters a digit. |
| Spectrum | `Spectrum.app` | F then 5. Holding 5 keeps the scan-list function. |

The Fusion preset includes the FM driver (`ENABLE_FMRADIO=ON`). Both user
interfaces run as apps (`ENABLE_FMRADIO_EMBEDDED=OFF`, `ENABLE_SPECTRUM=OFF`).
Building the apps does not install them. To install both in one go, run

```bash
tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX build/Apps/BroadcastFM.app build/Apps/Spectrum.app
```

| Included targets | TK11 support |
| --- | --- |
| `aprs`, `pocsagrx` | APRS and POCSAG at 1200 baud have received frames on a TK11. |
| [acarsrx](App/apps/acarsrx/) | The TK11 build decoded Flipper Zero test signals. Aircraft reception remains unverified. |
| [atisrx](App/apps/atisrx/), [atisdscrx](App/apps/atisdscrx/) | ATIS RX and DSC RX, for the marine VHF. Both work on a TK11 (2026-12-31). |
| `spectrum`, `spectrum3d`, `foxhunt`, `channelbook` | Radio and channel tools. Spectrum runs as an app with the resident spectrum disabled. |
| `geonav`, `qrmap` | Open GeoNav from a position in APRS. QR Map requires a sender that supplies its position format. None of the included apps currently does that. |
| `beam`, `beacon`, `tonecall` | Can transmit. Only tested in the simulator. |
| `badapple`, `breakout`, `cube3d`, `minesweeper`, `plasma`, `rapidroll`, `resistor`, `snake`, `sokoban`, `spaceimpact`, `tetris` | Games, demos and tools. |
| `fm` | Broadcast FM with 48 presets. A failed transfer to the FM receiver no longer counts as a station during a scan. |
| [flashmap](App/apps/flashmap/) | Read the TK11 flash by zone, in hex or text. Use the TK11 build of this app. |
| [rflog](App/apps/rflog/) | View and clear the RX/TX history. Enable recording in **Radio → RfLog** (off by default). |
| [sysinfo](App/apps/sysinfo/) | Firmware, memory, AP8048, battery, channels and QR codes for this project. |

Update Fusion before installing FlashMap, RF Log or SystemInfo. Open Apps with F then 7.
FlashMap reads the physical layout. Config M can temporarily have sectors elsewhere.
RfLog is set per config. All configs share the same history of up to 512 receptions
and transmissions. The firmware also exports the log to K5Viewer.

In SystemInfo, keys 1 to 8 jump between sections. The two QR codes are also in
**Display → SysInf**. CODE points to the [TK11 repository](https://github.com/armel/uv-tk11-firmware-custom)
and WIKI to [its wiki](https://github.com/armel/uv-tk11-firmware-custom/wiki).

### Other UV-K1 apps

The following UV-K1 v8.0.0 apps have known limitations on the TK11.

- **10 open but receive silence.** They need the received audio.
  ACARS RX, AF Scope, AF Spectro, AIS RX, Sig Finder and
  the five Sonde apps listed below. The installer warns about each of them.
  For ACARS RX, use the [TK11 version](App/apps/acarsrx/).
- CW Mem Edit needs CW Mem.
- **13 are refused**, with the reason. CW Keyer, CW Mem, CW Trainer, CW USB, EPIRB 406,
  Hell Maze and Scan 406 use the registers of the UV-K1's chip. AirCopy, KISS TNC, PMR446,
  SSTV and the UV-K1 builds of FlashMap and SystemInfo require services unavailable here.
  Use the TK11 builds of FlashMap and SystemInfo above.

### Radiosondes and received audio

**Sonde, Sonde M10, Sonde M20, Sonde MRZ and Sonde RS41 cannot decode live
telemetry with this port.** The UV-K1 apps expect a stream of received audio.
On the TK11, [`af_capture_sample()`](App/apps/app_overlay.c) returns a constant
2048 (the midpoint of a 12-bit sample) to these apps. Opening an app, hearing
a signal or seeing a strong RSSI tells you nothing about the samples it receives.

No input on the AP8048 has been verified to carry demodulated RX audio. Microphone
samples cannot establish that such an input exists. A software-only solution
remains unproven. APRS uses the radio modem directly. The adapters below, for POCSAG
and for ATIS and DSC, reconstruct one kind of 1200-baud bit stream each, so they cannot
supply general RX audio.

For each sonde type, first demonstrate a usable sample stream or a compatible
modem mode on the TK11. Then compare several complete frames with a reference
decoder on the same signal, checking the frame integrity, identifier and position.
Until then, treat the app as a UI test only.

### Decoders

**ACARS RX** samples the upper byte of BK4829 register 0x62 at 12 kHz.
You can leave the VFO in AM. The [TK11 overlay](App/apps/acarsrx/) temporarily
sets the chip to FM wide and decodes changes in signal level directly.
Fusion restores the VFO settings on EXIT. This setup decoded Flipper Zero
test signals at 433.650 MHz on a real TK11 (2026-12-31). Reception of
classic AM ACARS from aircraft remains unverified.

**POCSAG RX at 1200 baud** uses the same `POCSAGRX.app` 1.0 as on the
UV-K1 and UV-K10 Pro. Tune the selected VFO in FM wide, then
open the app. It has exclusive use of the BK4829 modem until EXIT. Background APRS
pauses during the app and resumes afterwards if enabled. APRS restores both tone
registers and AFC before handing over the modem. POCSAG now starts the modem
once, when the app begins listening after setting up the audio path and waiting
50 ms. This sequence needs testing on a TK11. A previous build sometimes showed
no sync even with an audible signal, including when booting directly into the app.
The [optional diagnostic build](tk11/archive/README.md#pocsag-reception-test)
can compare hardware and software sync on the same frequency.

The TK11 buffers one batch to identify polarity, adding about half a second of delay.
It supplies eight samples per bit to POCSAG RX 1.0. While capture is open, this
app's sample clock pauses for the keyboard and display so the decoder keeps every
buffered bit. Radio acquisition and the millisecond clock continue during the pause.
The app still decodes the messages and keeps its history. Its preamble indicator
reflects the reconstructed 1200-baud stream after hardware sync. It cannot detect
other rates or receive 512 baud on this path. The [ARM test](tk11/archive/tests/test_pocsag.py)
runs the unchanged binary with simulated modem data. The revised playback timing has
been tested in simulation and still needs verification on a TK11.

**ATIS RX and DSC RX** are the apps of the UV-K1, unchanged. ATIS identifies the
boats of inland waterways at the end of each transmission, DSC carries the calls of marine
channel 70 (156.525 MHz). [An adapter](App/apps/dsc_rx.c) reads their two tones, 1300 and
2100 Hz, with the modem settings that receive APRS here, then plays the bits to the app.
Tune the VFO in FM first. Background APRS pauses until EXIT.

**Both work on a real TK11** (2026-12-31), although the chip was not made for these tones. Weak
signals and the share of calls lost were not measured, nor compared with a UV-K1.
[A check](tk11/archive/tests/check_dsc.js) runs the adapter against a simulated modem and the reference
decoders of the two apps. If reception disappoints, a
[diagnostic build](tk11/archive/README.md#atis-and-dsc-reception-test) compares two settings on the radio.

**APRS is received another way,** with the data modem inside the radio chip. `Fusion` listens on
the channel of the main screen when the menu AprsRx is on, and the APRS app of the UV-K1 shows the
frames, the last ones even after a power cut. AprsRx keeps the radio out of battery save. The
settings of the modem come from a [trial app](tk11/archive/apps/aprstest/). **It receives on a real
radio** with the APRS app open; weak signals were not compared with another radio.

**On the main screen,** one tester decoded about two frames out of three with AprsRx on
(2026-12-29). On a fixed FM channel without a receive tone or code, the squelch now switches the
speaker while the modem keeps running. This prevents a brief squelch closure from resetting the
receiver in the middle of a frame. In simulation, all nine [recorded frames](tk11/archive/apps/aprsraw/)
survived a 30 ms closure during each frame. Fusion also filters masked tail flags
that arrive alongside modem data and keeps the receiver awake while AprsRx is
enabled, including when reception resumes after an app. Intermittent silent
receptions on the main screen are still under investigation.
Scanning, dual watch and channels with a receive code retain their usual radio setup.
K5Viewer over the cable can still stall the main loop for up to 0.3 s.

**With AprsRx on, the frames are heard as they come in.** The modem disturbs one of the three measures of the squelch,
the glitches: the frames were decoded, but the speaker stayed closed
([measured on a radio](tk11/archive/apps/soundtest/)). While it receives APRS, `Fusion` opens the squelch on the level
and the noise only, with a lower limit for the noise, that of squelch level 6: without it, the squelch opened by itself
with nobody there. Confirmed by ear on a radio (one tester, 2026-12-29).
So with AprsRx on, a very weak station may need squelch 0 to be heard; the modem reads its frames whether the squelch is
open or not. A channel without a code does not cut the tail of a transmission.

**It is sent as on the UV-K1:** the APRS app makes the two tones with the radio chip. It sends
beacons and messages, AprsAk acknowledges those you receive, and AprsBn goes on with the beacons
once the app is closed. It needs the menu MyCall, at most six letters or digits. **It sends on a
real radio too.** Not noted: whether AprsAk and AprsBn were tried, and the deviation was not measured.

Switched off inside an app, the radio comes back to it at the next start; hold a key while
switching it on to avoid that. If an app crashes, the radio shows `APP CRASHED`, then restarts.
An app is not isolated from the rest: only install those you trust. The rules for an app are at the
top of [`App/apps/app_overlay.h`](App/apps/app_overlay.h).

## Channels and settings with CHIRP

The driver is `f4hwn.chirp.tk11.v8.0.0.py`, next to those of the other radios in
[uv-k1-k5v3-chirp-driver](https://github.com/armel/uv-k1-k5v3-chirp-driver). In CHIRP,
turn on *Help > Developer Mode*, load it with *File > Load Module*, then choose
*Quansheng*, *TK11 (F4HWN Fusion)*, with the radio switched on normally. It needs this build
or a later one, which tells CHIRP that the radio is a TK11.

For memories between 630 and 840 MHz, use the TK11 driver with a continuous
RX range. Older copies reject those frequencies before upload.

It holds the 1024 channels, the VFOs and the settings, but not the calibration, which stays
in the radio. Do not use the driver of the UV-K1: it would accept a TK11, and show
functions that this port does not have.

## What works differently from the UV-K1

- **Limited transmission.** 136 to 174 and 400 to 470 MHz: see [Transmitting](#transmitting).
- **Wide RX from 0.15 to 1300 MHz.** The keypad now accepts 630 to 840 MHz.
  The second chip provides the local oscillator below 18 MHz and from 580 MHz
  up to, but excluding, 760 MHz. Reception is direct again at 760 MHz.
  The [UHF conversion plan](tk11/docs/tk11-factory-data.md#uhf-reception)
  has been checked in simulation. Sensitivity and image rejection need testing on a radio.
- **One receiver.** Dual watch alternates between the VFOs, as on the UV-K1.
- **Keys.** `V/M`, `A/B` and `BAND` are shortcuts for F+3, F+2 and F+1. LEFT and
  RIGHT stand for UP and DOWN.
- **Boot modes without PTT**, since PTT at power-on starts the bootloader: hold
  MENU for the slots, the upper side key for the hidden menus, or the `SetKey` key for
  RescueOps. When `SetKey` is MENU, its default, the lower side key takes its place.
- **Squelch thresholds of the original firmware**, for each band. Without usable
  factory data, generic ones are used
  ([details](tk11/docs/tk11-factory-data.md#use-in-this-port)).
- **One LED.** The processor only commands the green one, so it also does what the red one does on the
  UV-K1: it blinks while the radio sleeps.
- **Light of the keys.** The six white LEDs under the keypad follow the light of the screen: the original firmware
  drives no pin for them alone. They stayed dark while this port limited that output to 8 mA.
- **Dimmed light.** No hardware pulse generator reaches A12, so the firmware dims the light in software.
  TIMER1 can update A12 between register reads when TIMER0 collects a batch of modem data.
  Saving the channel can still interrupt the pulses even when no sector needs erasing
  (see [Settings storage](#settings-storage)). For a short page write, the firmware now applies part of the
  correction in advance, measures the pause with TIMER1 and adjusts the next pulses. This has been tested
  in simulation only. During an erase the light stays off unless it is near full brightness. It stays at
  full brightness while slot M or a configuration is copied, and while a slot is erased: one sector after the
  other, the screen would blink.
- **One battery.** BatTyp only offers `2500 TK11`: 7.4 V, 2500 mAh, 8.4 V charged. The percentage follows a typical curve
  for this kind of battery, not one measured on a TK11. The battery is low below 6.80 V, as with the original firmware;
  below 6.40 V the radio stops transmitting, then goes to sleep. BatCal corrects the voltage shown.
- **Default calibration** of the S-meter.
- **Overlay apps**, but not all of them (see above).
- **No asset packs.** On the UV-K1, fonts, icons, menu labels and QR codes had to leave the small flash of the microcontroller.
  Here the program runs from the large one: they stay in it.
- **Left out:** USB, AirCopy, voice, NOAA, DTMF calling.

## Settings storage

The 2 MB flash memory is shared with the program and the data of the original
firmware. On its first start the firmware takes 14 sectors of 4 KB, each at its place in
the layout below, or in a page of the overlay apps when that place is not blank.
Apart from the apps, the logs, the slots and the configs, it only ever writes there, unless a computer asks to free
a sector (see above). A slot or a config is only used if its place is entirely blank. Settings that an earlier build left elsewhere are moved to
their place at the first start of this one: each sector is copied and checked before the old
one is erased, so that a power cut never loses them. That is a one-way trip: an earlier build
flashed afterwards starts with blank settings. The channels, settings and calibration of the original
firmware (from `0x080000` to `0x0A0FFF`) are never modified. Only its squelch, band
plan and one HF setting are used. Without enough blank sectors the radio shows
`NO FLASH SPACE` and forgets its settings when switched off.

The VFOs and the settings change all the time, sometimes with a single key. Their two sectors hold 512 bytes of content, then a log:
each change is added to it, and the sector is only erased, and written again, once the log is full, about every 200 changes. The
radio no longer stops for that at each key, and the flash wears less. CHIRP and the tools on the serial port see no
difference. An earlier build does not know this log: flashed afterwards, or started from another slot, it shows the VFOs and settings
as they were at the last full rewrite. If it changes some, they are the ones that count from then on.

Each log page is written and verified with the new records marked as pending.
A second program operation commits them. This protects against a partial write
changing an unrelated VFO setting. A power cut can still lose the last change
or interrupt a full sector erase. The extra write time needs measuring on hardware.

## Flash layout

It follows the [map of the UV-K1](https://armel.github.io/flash-map/), with fewer slots and configs, and more room
for the program and the apps. The transaction workspace remains reserved.
The addresses are in [`App/driver/flash_layout.h`](App/driver/flash_layout.h).

| Addresses | Use | Size |
| --- | --- | --- |
| `0x000000`-`0x007FFF` | Bootloader | 32 KB |
| `0x008000`-`0x036FFF` | Running firmware | 188 KB |
| `0x037000`-`0x07FFFF` | Unused: erased by every update | 292 KB |
| `0x080000`-`0x0A0FFF` | Original firmware: channels, settings, calibration | 132 KB |
| `0x0A1000`-`0x0AFFFF` | Left alone, next to the factory data | 60 KB |
| `0x0B0000`-`0x0B0FFF` | Directory of the settings | 4 KB |
| `0x0B1000`-`0x0B2FFF` | Calibration and logo of Fusion | 8 KB |
| `0x0B3000`-`0x0B4FFF` | Multiboot state: the slot that runs, the config in use | 8 KB |
| `0x0B5000`-`0x0BCFFF` | RX/TX log shared by all configs | 32 KB |
| `0x0BD000`-`0x0BEFFF` | APRS log: the last frames received | 8 KB |
| `0x0BF000`-`0x0BFFFF` | *Reserved:* workspace for transactions | 4 KB |
| `0x0C0000`-`0x0C4FFF` | Free | 20 KB |
| `0x0C5000`-`0x0C8FFF` | Original firmware: sound | 16 KB |
| `0x0C9000`-`0x158FFF` | Slots M, 1, 2 | 3 × 192 KB |
| `0x159000`-`0x179FFF` | Configs M, 1, 2 | 3 × 44 KB |
| `0x17A000`-`0x1FAFFF` | Overlay apps, 129 pages of 4 KB | 516 KB |
| `0x1FB000`-`0x1FBFFF` | Journal of the overlay apps: which one to come back to | 4 KB |
| `0x1FC000`-`0x1FFFFF` | Settings of other firmware, and a sector of the bootloader | 16 KB |

M is the main firmware, or the main config. A slot is a header of 4 KB, then the image. When a zone moves, the layout gets
another number (`LAYOUT_VERSION`, 2 today): it is in the image, the radio gives it over the cable, and the tools
refuse to work with another one. On a radio first started with an earlier build, the settings stay where they were until
this one can move them (see [After another flash layout](#after-another-flash-layout)).

The logo of the original firmware, at `0x156000`, is inside slot 2. UV Studio
frees its sector when it writes this slot, and puts the logo back with its factory restore. Without UV Studio, free it
first (see above).

The bootloader erases everything from `0x008000` to `0x07FFFF` at the start of an
update, even for a small image: nothing that must last can go there. The linker script
limits the firmware to 188 KB, so that it always fits in a slot. The reasons behind the
other choices are in the header file, and on the [memory page](tk11/docs/tk11-memory.html).

## Transmitting

Fusion transmits, tried on a real radio with a good sound, judged by ear. **Its purity was not measured, its power only roughly.**

It does so as the original firmware does ([details](tk11/docs/tk11-transmit.md#how-this-port-transmits)), within limits that no menu lifts:

- from 136 to 174 and from 400 to 470 MHz only, the bands that the factory measured on each radio;
- never above the high power set in the factory for this radio; without a sound factory calibration,
  it does not transmit;
- FM only. The overlay apps have the same limits, except that `TxTOut` does not cut them.

Inside these limits the menus work as on the UV-K1:

- `F Lock` chooses the plan. **By default it opens 137 to 174 and 400 to 470 MHz**: choose the plan of your country, for
  example CE for 144 to 146 and 430 to 440 MHz;
- `TXLock` off, on a channel, lifts the plan of `F Lock` for it;
- `TxTOut` is the longest transmission, from 30 seconds to 15 minutes, 1 minute by default. The radio was not tried for
  long at high power: watch how hot it gets.

**PTT1 transmits on A and PTT2 on B**, regardless of the selected line. In single-VFO mode
the screen temporarily shows the transmitting line. The A/B selection stays unchanged.
Each button uses its own line's transmit frequency, shift, power, tones and locks.
If that line cannot transmit, the radio gives a warning and stays in receive.

Dual watch pauses on the transmitting line for a reply. Cross-band keeps its configured
receive line, or the main line when combined with dual watch. In OnePush mode the first
press selects the line and a second press on either PTT ends the transmission.

For a 1750 Hz repeater tone, hold either PTT and press SIDE2. You can also assign `1750Hz` to a key.
A short press sends one second of tone. A long press sends it until release or `TxTOut`.
The `D ST` setting controls whether you hear it through the speaker.

For hands-free FM transmission, choose `Radio → VOX` (off by default). Level 1 is the most
sensitive, level 10 needs the loudest voice. Hold `7` or assign the `VOX` key action to toggle
the selected level. `F + 7` still opens the apps menu. The status line shows `VX` when VOX is on.

With VOX enabled in FM, return to `Radio → VOX` to check the microphone without triggering
VOX. `Peak` shows the highest microphone reading in the last 100 ms and `Trig` the current
threshold, both in raw BK4829 units. Both appear for the saved level. `Audio → Mic` changes the
gain for both VOX and PTT.

On the main screen, give the radio 800 ms of quiet after leaving the menu. It measures the
background and raises the factory thresholds if needed. VOX samples register 0x64 every 10 ms.
Five consecutive readings above the threshold start transmission. One second below the release
threshold ends it. PTT can take over, and after a timeout VOX waits for silence.
Battery saving pauses while VOX is on. If the factory thresholds are missing or inconsistent,
the menu shows `N/A`.

The 1750 Hz shortcut and VOX both worked in the simulator and on a TK11.

The menu `Power` (or F+6) works as on the UV-K10 Pro, from the factory calibration of the radio:

| Level | In the menu | Setting | Read on one radio |
| --- | --- | --- | --- |
| LOW 1 to LOW 4 | < 20, 125, 250, 500 mW | Below the low one, set for each band after measures | They go up one after the other on both bands; LOW 4 gives about 0.5 W at 433.5 MHz |
| LOW 5 | 1 W | Low power of the original firmware | About 0.8 W at 145.5 MHz, 1 W at 433.5 MHz |
| MID | 4 W | Its medium power | About 4 W at 145.5 and 433.5 MHz |
| HIGH | 7 W | Its high power | About 6.5 W at 145.5 MHz, 6 W at 433.5 MHz |

The manual gives 10 W at most on both bands. Up to 2026-12-29 every level gave what LOW 5 gives now: a VFO or channel left on LOW 1 is now weaker.

When it refuses, the screen says why:

| Screen | Reason |
| --- | --- |
| `TX BAND` | The frequency, or that of the channel with its offset, is out of the two bands |
| `TX CALIB` | No sound factory calibration for this band |
| `TX F LOCK` | Forbidden by the menu `F Lock`, and `TXLock` is on |
| `TX CABLE` | Wait for the six-second configuration timeout, then release PTT before pressing it again. |
| `TX NOT FM` | The mode is not FM |
| `TX DISABLE` | This firmware only receives, like `Custom` (option `ENABLE_RX_ONLY`) |

Serial bursts also inhibit manual PTT for about 200 ms after the last byte.
Release PTT after the traffic stops. A steady low level without recognisable data
can still look like a button press. See the [PTT checks](tk11/docs/tk11-transmit.md#ptt-and-the-serial-port).

On a radio in channel mode, digits choose a channel: go to frequency mode (F+3, or `V/M`) before typing 145500.

For the first tries: a 50 ohm dummy load in place of the antenna, a few seconds at a time, and a
second radio to listen. Stop if the radio gets hot. For a radio that only receives:

```bash
./compile-firmware.sh Fusion -DENABLE_RX_ONLY=ON
```

## Checks

**The present flash layout (3 slots, 3 configs, 188 KB for the program, 129 app pages) has not run on a real radio yet.**
What follows was tried with the one before: 5 slots, 5 configs, 112 KB and 96 app pages.

On a real TK11 with a 6.x bootloader, these work: flashing, start-up, the serial
protocol, the backup of the factory data, the memory map, the copy of the whole
flash, freeing the sector of the logo, the squelch with the factory thresholds,
judged by ear, the settings at their place, and the CHIRP driver.
Installing Snake and Tetris, then playing them, works on a real TK11 too. No other app
was reported, nor a crash of an app.

On a second one, with the 5.00.01 bootloader, going back to the official firmware 5.00.19
with `flash.py` works, then the encrypted image starts and works, and the tools read its
flash memory. The rest of the list above was not reported for it. Its squelch opened too easily: its factory
thresholds were left out because its band plan is blank. They are used now, as on the first radio, and it is good, judged by ear.

Everything else was only checked on a computer. An earlier image, without the
factory squelch and the backup command, was run instruction by instruction in a
simulator of the Cortex-M3, the flash memory, the LCD, the keypad, both radio
chips, the FM receiver and the serial port: boot, tuning in HF, VHF and UHF,
squelch, S-meter, spectrum, FM, scan, power save, serial protocol, K5Viewer, low
battery, full flash, and random key presses including PTT. No transmission and no
write outside the reserved sectors was seen.

`flash.py` was written again since, as were the startup code and the linker script. It passes its
tests against simulated bootloaders, which follow the code of the real ones, lost answers
included. With the same options, the image has the same functions as before, of the same
sizes. Then this image was flashed with this tool on the
two real radios, with a 6.x and a 5.x bootloader, and works on both.

Transmitting was first tried on a simulated TK11, with the calibration of the two real radios.
A press on PTT sends to the radio chip the same commands as the original firmware at its three powers, whose functions run next
to it, in the same order and with the same waits. Out of the two bands, or with a damaged calibration,
nothing is sent. Then it transmitted on a real one, and the microphone works. The power was read on a power meter; purity and deviation were not measured.

The factory squelch and the backup command were tested apart, by running their code
on a computer with the data of a real radio or made-up data. So was the memory map,
with several made-up RAM sizes, before it ran on a radio. The copy of the whole flash
was tested the same way first. So was freeing a sector; putting it back has not
been tried on a radio yet.

The flash layout was first checked on a computer: the zones against the copy of a real
flash, the choice of the sectors on 1200 made-up ones, and the move of the settings on
that copy and on 8000 made-up radios, with a power cut at every write. `test_layout.py` also exercises the settings
log on 2400 simulated radios, including a cut between the two writes. Power cuts and
occupied places were not tried on a radio: copy the whole flash (see above) before flashing.

The overlay tests run the firmware on a simulated TK11 with a virtual flash, screen,
keypad and cable. The 29 default apps open there, take keys and leave without a crash.
Shortcut tests cover missing apps and changes of slot.
Three apps made to crash, power cuts, a noisy line and
pages already in use were tried as well. The simulator catches the crash its own way: the
code that does it on the real chip has not been tried.

The slots and configs were tried on this simulated TK11 first, with a 6.x and a 5.x bootloader. It
starts slots 1, 2 and M, and compares the program area with what the cable would have written. The
power was cut in the middle of every single change of the flash while a slot is started, while slot M
is made and while a config is copied: either the previous program starts, whole, or the radio waits for the cable. Damaged slots,
writes that fail, a flash that refuses to be erased, a lost state and zones that hold something else
were tried as well. Then multiboot was used on the two real radios, and works on both: on the 5.x one,
with another program in slot 1, which the real chip had to write over the running one. The configs work
on a real radio too. No power cut was tried there, and the time of a copy was not measured.

The light of the keys, and the LED that blinks while the radio sleeps, work on a real radio. The blinking was
checked on the simulated TK11 first.

The filters of each band, which earlier builds did not switch on, are compared with what the real functions of the
original firmware ask of the radio chips. They run on both real radios; how much they improve reception was not measured.

The CHIRP driver was tested with the real modules of CHIRP and the code of this firmware,
through a simulated cable: every choice of every setting, 5000 memories, and the
refusal of the other radios. Then it was used with a real TK11.

None of this can tell: sensitivity, audio quality and level, real timings, or LCD
contrast.

## Layout

The same as the UV-K1 and UV-K10 Pro firmwares. What only concerns the TK11, besides the
firmware, is in `tk11/`.

| Path | Content |
| --- | --- |
| `App/` | Fusion. The TK11 drivers are in `App/driver/`, under the UV-K1 names; the overlay apps in `App/apps/` |
| `Core/` | Startup code, linker script, RAM test, launch of the apps |
| `Drivers/` | CMSIS, and the library of MVSilicon (`driver.a`) |
| `cmake/` | Toolchain, checks of the image, of the printf formats and of the code that replaces the program |
| `CMakePresets.json`, `compile-firmware.sh` | Options and build |
| `tk11/flash/` | `flash-firmware.sh`, and `flash.py` which it starts |
| `tk11/tools/` | Backup of the factory data, memory map, flash copy, sector freeing, slots, installation of the apps |
| `tk11/docs/` | Map of the factory data, how the original firmware transmits, and an interactive page on the memory (`tk11-memory.html`) |
| `tk11/archive/` | Dumps of the radio (private), outputs of the tools, analysis scripts and tests ([index](tk11/archive/README.md)) |

There is no `Middlewares/`: it only holds the USB of the UV-K1. The sources of the overlay apps
stay in the UV-K1 project, since their files run on both.

## Licences

Fusion is under the Apache License 2.0 (`LICENSE`, `NOTICE`, which also lists the parts that
come from others).

`Drivers/AP8048_Driver/driver.a` is the only part whose licence is not known: it is a binary
library of MVSilicon, the maker of the chip. Settle this with them before
publishing the sources or an image.

This port was made possible by information obtained from Quansheng that I had not explored yet,
by the notes of Mikhail [@fagci](https://github.com/fagci/tk11-fw), and by the work of
[@Daniel-Mor](https://github.com/Daniel-Mor) on the
[encryption of the 5.x firmware](https://github.com/fagci/tk11-fw/issues/2).
