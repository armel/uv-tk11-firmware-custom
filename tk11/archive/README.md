# Archive of the TK11 port

Everything that helped to understand the memory of the TK11: what was read from the
radio, what the tools printed, the analysis scripts and the tests.

| Folder | Content | Can be published |
| --- | --- | --- |
| `dumps/` | Bytes read from the radio, and files extracted from them | **No**: ignored by Git |
| `firmware/` | Official firmware of Quansheng, to restore a radio, and an earlier image of Fusion | **No**: the first is not ours |
| [`outputs/`](outputs/) | Text the tools printed with the real radio | Yes |
| [`analysis/`](analysis/) | Scripts that decode the dumps | Yes |
| [`tests/`](tests/) | Tests of the tools and of the firmware, without a radio | Yes |
| [`apps/`](apps/) | Small overlay apps that try something on the radio | Yes |

The tools that talk to the radio stay in [`tools/`](../tools/). What was learnt is in
[`docs/`](../docs/): the [page on the memory](../docs/tk11-memory.html) and the
[map of the factory data](../docs/tk11-factory-data.md).

Run every command from the root of the project.

## `dumps/`: keep them, do not publish them

A name holds the date and time at which the tool was started. A dump is never
overwritten: each reading creates a new file.

| File | Area | Content |
| --- | --- | --- |
| `tk11-flash-20261229-011131.bin` | whole flash, 2 MB | **The full backup**: bootloader, program, the 999 original channels, calibration, settings |
| `tk11-boot5-flash-20261229-044416.bin` | whole flash, 2 MB | **The full backup of the second radio**, with a 5.x bootloader. Its bootloader and its program are encrypted in there |
| `tk11-factory-20261229-002918.bin` | `0x090000`-`0x0A0FFF` | Original VFOs, settings and calibration, without the channels |
| `tk11-sector-156000-20261229-011131.bin` | `0x156000`, 4 KB | Logo of the original firmware |
| `tk11-sector-0a2000-20261229-011131.bin` | `0x0A2000`, 4 KB | 77 bytes of value 1, unknown use |
| `tk11-logo-20261229-011131.png` | `0x156000` | The same logo, as a picture |
| `tk11-sound-20261229-011131.wav` | `0x0C5000` | Original sound; the speed of 8 kHz is a guess |
| `tk11-leftovers-<address>-<date>.bin` | from that address | What `free_sector.py --all` erased after a change of flash layout; blank where it left something. The original logo also has its own `tk11-sector-156000-<date>.bin` |
| `SHA256SUMS` | | Checksums of all these files |

Without `boot5` in its name, a file comes from the first radio, with a 6.x bootloader.
The last four files were extracted from its full backup, not read again. That backup
predates the freeing of `0x156000`: it still holds the logo.

Check that nothing was damaged:

```bash
(cd tk11/archive/dumps && shasum -a 256 -c SHA256SUMS)
```

After a new dump, write the list again:

```bash
(cd tk11/archive/dumps && shasum -a 256 *.bin *.png *.wav > SHA256SUMS)
```

## `firmware/`: go back to the original

`tk11_v5.00.19_eng.bin`, only for a 5.x bootloader, comes from the archive
`tk11-firmwarecpsupgrade-tool-2025.10.17.zip` of
[simonthewizard.com](https://simonthewizard.com/2025/12/20/quansheng-tk-11-firmware-update-tool-cps-click-to-download/):
the site of Quansheng no longer showed its downloads. Its internal checksum is right.

`tk11_v5.00.19_eng.boot6.bin` is the same firmware, taken out of its container and decrypted to a
plain program (`tk11/tools/code_key.py`): the form a 6.x bootloader needs. It is a spare for the
6.x radio, whose original firmware was erased before its first dump. Its signature check passes on
that radio (`tk11/archive/analysis/check_signature.py`, confirmed 2026-12-30), and it
starts there (2026-12-31, through the factory restore of UV Studio, which decrypts the official file itself).
Flashing it needs `flash.py --raw`, because the official firmware is larger than a Fusion slot and
uses only some exception vectors, which the normal check refuses; it overwrites Fusion's program
only, and Fusion can be flashed back.

`f4hwn.fusion-20261229-before-multiboot.bin` is Fusion as it was before multiboot, the last image
that was tried on both radios. `tk11/flash/flash-firmware.sh` also takes a file, and encrypts it for a 5.x
bootloader. The channels and settings stay where they are.

`f4hwn.fusion-20261229-fm-spectrum.bin` is the build of the same day with the FM radio and the spectrum, to try
multiboot: a slot that holds the program already running is started without any copy, so a test needs another program.

Both use the earlier flash layout: `flash.py` only sends them with `--raw`, to a 6.x bootloader, and `slots.py` refuses them.
Started on a radio with the present layout, they would take its slots and apps for something else. To test multiboot, compile another preset.

## `outputs/`: what the radio answered

| File | Command | Result |
| --- | --- | --- |
| `20261229-backup_factory.txt` | `tk11/tools/backup_factory.py` | 68 KB read, plausible HF value |
| `20261229-231503-screen.txt` | `tk11/tools/screen.py` | Sound Test 0.3, page `FRAMES`: noise and glitches with nobody there, then five APRS frames |
| `20261229-memory_map.txt` | `tk11/tools/memory_map.py` | 128 KB of RAM, 1252 KB of blank flash where Fusion looks for room |
| `20261229-dump_flash.txt` | `tk11/tools/dump_flash.py` | 448 of 448 blank sectors confirmed byte by byte |
| `20261229-dump_flash-boot5.txt` | `tk11/tools/dump_flash.py` | The same on the second radio: 449 of 449 blank sectors confirmed, nothing yet where the apps go |
| `20261229-free_sector.txt` | `tk11/tools/free_sector.py` | Sector `0x156000` (logo) saved, then erased |
| `20261229-compare_radio.txt` | `tk11/archive/analysis/compare_radio.py` | After that: nothing else changed, except the end of the program, which had just been flashed |

To keep the output of a tool, add `| tee tk11/archive/outputs/<date>-<tool>.txt` to its
command. Not with `free_sector.py`, which asks a question.

## `analysis/`: read the dumps again

| Script | Purpose |
| --- | --- |
| `sectors.py` | Lists the sectors in use in a full dump; `--extract` takes out the isolated sectors, the logo and the sound |
| `compare_radio.py` | Compares the radio with a full dump, to see what changed since; only reads, in about a minute |
| `compare_dumps.py` | Compares the full dumps of two radios: bootloader, factory data, use of the sectors |
| `calibration.py` | Decodes squelch, power, battery, VOX and band plan |
| `check_signature.py` | Tells whether the official firmware 5.00.19 would accept a radio: it listens to the number of the chip announced by the bootloader and checks the signature at `0x1FF000` of a dump, without writing. Only useful to judge a 6.x radio before trying a decrypted 5.00.19 on it |
| `factory_transmit.py`, `factory_transmit.c` | Runs the functions of the official firmware that receive and transmit, and lists what they write to the radio chips, or their squelch thresholds (needs Docker) |

```bash
python3 tk11/archive/analysis/sectors.py tk11/archive/dumps/tk11-flash-20261229-011131.bin
```

```bash
python3 tk11/archive/analysis/calibration.py tk11/archive/dumps/tk11-flash-20261229-011131.bin
```

```bash
tk11/flash/.venv/bin/python tk11/archive/analysis/check_signature.py -p /dev/cu.usbserial-XXXX
```

```bash
python3 tk11/archive/analysis/compare_dumps.py tk11/archive/dumps/tk11-flash-20261229-011131.bin tk11/archive/dumps/tk11-boot5-flash-20261229-044416.bin
```

```bash
tk11/flash/.venv/bin/python tk11/archive/analysis/compare_radio.py -p /dev/cu.usbserial-XXXX tk11/archive/dumps/tk11-flash-20261229-011131.bin
```

## `tests/`: check without a radio

| Script | What it tests |
| --- | --- |
| `test_layout.py` | The flash layout: same zones, limits and layout number in the firmware, the tools and the docs, free in the dump, respected by the storage driver. The move of the settings of an earlier build, with a power cut at every write. The log of the VFOs and settings: power cuts, writes that fail, an older firmware in between |
| `test_serial.py` | All the tools of `tools/` that use the serial port, against a fake radio: noisy line, power cuts, refusals |
| `test_boot_version.py` | `tk11/tools/boot_version.py` and `tk11/tools/boot_connect.py`, against a fake bootloader; the first must never send anything, the second only connection requests, in both protocols for a 4.x |
| `test_serial_speed.py` | `tk11/tools/serial_speed.py`, against fake radios with a right, slow or fast oscillator, and a silent one, and its timing of long answers; it must only send the identification request and flash reads |
| `test_flash.py` | `tk11/flash/flash.py`, against fake 4.x to 8.x bootloaders that follow the code of the real 5.x and 6.x ones, and a fake 4.00.03 that follows the description of its older protocol: plain and encrypted images, lost replies, and the refusal, before anything is sent, of damaged images and of those with another flash layout |
| `test_code_key.py` | `tk11/tools/code_key.py`, the encryption of the 5.x programs, with the official firmware |
| `test_check_signature.py` | `tk11/archive/analysis/check_signature.py`, against a fake bootloader: reads the chip number, judges a forged signature, and sends nothing. Needs the official firmware |
| `test_squelch.py` | The factory squelch, with the calibration of two radios, compared with the real function of the official firmware, then with damaged data |
| `test_transmit.py` | PTT, OnePush, serial bursts, transmit limits and rejection of the receive IF. Compile `Fusion` and `Custom` first. |
| `test_tx_controls.py` | Fusion on the simulated radio. Checks 1750 Hz, microphone gain, VOX using simulated BK4829 register 0x64 samples, PTT takeover, settings, timeouts and serial activity. |
| `test_front_end.py` | Compares filter selection with the original firmware and the UHF conversion table with the flash backups. Checks both PLLs across boundaries, sleep and wake. |
| `check_aprs_send.js` | The modem of the local APRS app with the clock and bus of a TK11, from 46.9 to 49.7 MHz, followed by an independent receiver. Run it with `node` |
| `check_aprs_clock.js` | How many APRS frames are read when the clock of the sender is off, with models of Dire Wolf, multimon-ng and the modem of the BK4829. Up to v8.0.1 a TK11 sends 2 to 3.5 % too fast: Dire Wolf reads most or some of them, the two others none, and two real TK11 did not read each other. The second table is with the clock measured by the firmware. Simulated, not measured on the air. Run it with `node` |
| `check_backlight.js` | Runs the backlight driver logic in JavaScript. Checks flash reads, writes and erases. Compares the worst 10 ms brightness error during an APRS FIFO read and a simulated channel save. Run it with `node` |
| `check_aprs.js` | The APRS receiver of the firmware, its C turned into JavaScript, against a simulated modem: noise, slow main loop, beeps, scan, and the main screen: squelch, sound, dual watch, false ends of transmission. Also nine frames recorded on a real TK11 (`aprs_recorded.json`). Run it with `node`, nothing to compile |
| `check_dsc.js` | The adapter of ATIS RX and DSC RX, its C turned into JavaScript, between a simulated modem and the Python models of the two apps: clock phase, polarity, voice before the call, wrong samples, calls in a row, beeps, noise. Run it with `node`, nothing to compile |
| [ACARS RX check](../../App/apps/acarsrx/test/check.sh) | Runs the TK11 overlay against simulated REG_62 readings from the six Flipper files. Checks both polarities, both display sizes, repair, rejection and the history. Requires a C compiler and Python 3. |
| `test_ram_probe.py` | The machine code that tests the RAM, in a small emulator |
| `test_chirp.py` | The CHIRP driver, with the real modules of CHIRP, against the fake radio; then what the firmware reads when it starts |
| `test_apps.py` | FM bus errors, installation, pages that are taken, FM and Spectrum shortcuts with missing and relocated apps, FM settings, spectrum sweep, FlashMap to the last byte, RF Log recording, recovery and protection of occupied sectors, SystemInfo counts and QR codes from both interfaces, crashes, power cuts and startup inside an app. Pass an output folder to save screenshots. |
| `test_pocsag.py` | Runs the local POCSAG RX binary, FSK adapter and interrupt driver with simulated modem data. Includes delayed sample requests during sync and across batches. Run separately with Docker after `./compile-app.sh pocsagrx`. |
| `test_lights.py` | The LED and the light of the screen on a simulated TK11: a minute without a key, the blinking of the sleep, the wake-up; a dimmed screen that does not blink while a slot is erased |
| `test_multiboot.py` | The slots on a simulated TK11, with a 6.x and a 5.x bootloader: start of a slot, damaged and foreign data, power cuts, update over the cable. With `--full`, a power cut in every single change of the flash, in about ten minutes |
| `test_multiconfig.py` | SetCfg and CpyCfg, all 12 SetFnt previews and the font saved per config, power cuts (all of them with `--full`), foreign data |
| `test_slots.py` | `tk11/tools/slots.py` with the same radio: installs the last build in slot 1, starts it and returns to M. Checks noisy lines, late answers, occupied zones and interrupted transfers. Then a radio that had another flash layout: nothing is lost, and `free_sector.py --all` puts it in order. Then a radio out of its box, with a 5.x and a 6.x bootloader: both slots start, and only the original logo has to go |
| `uvstudio_bench.py` | Not a test on its own: serves UV Studio, as it is, with a simulated radio at the end of its serial port, a new one and one with the earlier flash layout. To try the page in a browser without a radio |
| `emulator.py`, `sources/radio.c` | The simulated TK11: the whole firmware and the real code of the apps, in the ARM emulator of Docker, with a simulated flash, screen, keypad, cable and clock |
| `common.py`, `sources/` | Compilation, fake radio (`sim.c`), fake flash (`alloc.c`, `move.c`, `saves.c`), start of the firmware (`startup.c`), fake registers |
| `chirp_app.py` | Loads the modules of CHIRP from the installed application |

The fake radio runs the real `uart.c`, `py25q16.c` and `ramprobe.c` of the firmware,
with the latest full dump as its flash. The tests need `clang`,
`arm-none-eabi-objdump`, a compiled firmware, and the two private dumps. `test_chirp.py`
also needs CHIRP in `/Applications`, and the driver in the folder `uv-k1-k5v3-chirp-driver`
next to this project. The overlay, slot and config tests need Docker. Run
`./compile-app.sh` here first for the app tests. It includes BroadcastFM.
Run the main suite with

```bash
tk11/archive/tests/run_all.sh
```

They prove nothing about the hardware: real time to erase a sector, write-protected
flash chip, cable.

## `apps/`: try something on the radio

| App | Question |
| --- | --- |
| [`aprstest/`](apps/aprstest/) | Can the data modem of the BK4829 receive APRS? **Yes:** version 0.2 decoded frames on a real radio. `App/app/aprs.c` now does it in the firmware, and receives on a real radio too |
| [`soundtest/`](apps/soundtest/) | Why is nothing heard while that modem receives? **The squelch stays closed:** the modem disturbs its count of glitches (0.3, on a real radio) |
| [`aprsraw/`](apps/aprsraw/) | Why is one APRS frame out of three lost? It records the raw bits of the modem on the computer. On a real radio the bits are right, but one frame out of ten was read too late. A first correction of `App/app/aprs.c` made it worse and was withdrawn |

## POCSAG reception test

This diagnostic build keeps the usual POCSAG RX 1.0 app. With the ARM toolchain
available, run these commands from the repository root.

```sh
cmake --preset Fusion -B build/Fusion-Pager -DCMAKE_C_FLAGS=-DTK11_POCSAG_PROBE
cmake --build build/Fusion-Pager
python3 tk11/archive/tests/test_pocsag.py --probe
```

On the TK11, use FM wide and a known 1200-baud signal. Record the top line after
the transmission. Between transmissions, press **5** and check the first letter
changes. This resets the peak and the counters. Repeat on the same frequency.

- **A** starts the modem once after the app's 50 ms audio settling delay.
  The BK4829 looks for the 32-bit POCSAG sync word.
- **B** asks the chip for the alternating 16-bit preamble pattern. Fusion
  searches the FIFO bit by bit for the 32-bit sync in either polarity,
  allowing up to two bit errors. Both paths use the same playback and app.

The line reads like `B -55+S01D19L01B01`. The number after the mode is peak
RSSI in dBm sampled at key polls. A plus means TIMER0 ran between the last
two polls. A persistent exclamation mark means no tick was seen.

| Counter | What it counts |
| --- | --- |
| S | Hardware sync indications, including preamble matches in B |
| D | FIFO events, even without a sync indication |
| L | POCSAG syncs starting a stream, from the chip in A or the software search in B |
| B | Batches passed to playback, before the app checks the codewords |

The test injects FIFO data in the ARM emulator. Only a radio can test whether
the chip actually acquires the preamble. The normal build has no extra key or
status line and uses A.

## ATIS and DSC reception test

Can the modem of the BK4829 read 1300 and 2100 Hz? It was made for 1200 and 1800 Hz, or 1200 and
2400 Hz. **Yes, with the first setting:** ATIS RX and DSC RX work on a real TK11 with the normal build
(2026-12-31). In a simulation of two generic receivers the second setting made fewer errors, but it was
never tried on a radio. This optional build compares them:

```bash
./compile-firmware.sh Fusion -DCMAKE_C_FLAGS=-DTK11_DSC_PROBE
```

```bash
./compile-app.sh atisrx atisdscrx
```

Never test on the marine band: a false distress alert is an offence. Tune the TK11 to 433.650 MHz in
FM, open ATIS RX or DSC RX, and play the files of [atisrx](../../App/apps/atisrx/test/flipper/) or
[atisdscrx](../../App/apps/atisdscrx/test/flipper/) with a Flipper Zero, about ten times. Note the top
line, press **5** for the other setting, and play them again.

The line reads like `A+ -60S03D45L01B02`: the setting (**A** is the one of the normal build), the
polarity of the last call, the highest level in dBm, then:

| Counter | What it counts |
| --- | --- |
| S | Sync words. The modem syncs on the silent carrier before the tones, or earlier in the noise: it then takes everything that follows, for up to 7 seconds |
| D | Data events, 64 samples each |
| L | Phasing sequences found: the modem reads the tones |
| B | Symbols of the last sequence with wrong check bits. Those after the end of the call count too: ATIS RX and DSC RX look for the end, not the adapter |

- **S and D stay still:** the modem does not sync on that carrier. **They go up but not L:** it gives
  something else than the tones. **L goes up but the app shows nothing:** too many wrong symbols.
- The normal build has no extra key or status line and uses A.

## What is not here

- The throwaway scripts that edited the code or the page once: their result is in the
  project.
- The notes of fagci and the kit of the manufacturer: see
  [fagci/tk11-fw](https://github.com/fagci/tk11-fw).
