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

`f4hwn.fusion-20261229-before-multiboot.bin` is Fusion as it was before multiboot, the last image
that was tried on both radios. `tk11/flash/flash-firmware.sh` also takes a file, and encrypts it for a 5.x
bootloader. The channels and settings stay where they are.

`f4hwn.fusion-20261229-fm-spectrum.bin` is the build of the same day with the FM radio and the spectrum, to try
multiboot: a slot that holds the program already running is started without any copy, so a test needs another program.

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
| `factory_transmit.py`, `factory_transmit.c` | Runs the functions of the official firmware that receive and transmit, and lists what they write to the radio chips, or their squelch thresholds (needs Docker) |

```bash
python3 tk11/archive/analysis/sectors.py tk11/archive/dumps/tk11-flash-20261229-011131.bin
```

```bash
python3 tk11/archive/analysis/calibration.py tk11/archive/dumps/tk11-flash-20261229-011131.bin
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
| `test_layout.py` | The flash layout: same zones in the firmware, the tools and the docs, free in the dump, respected by the storage driver. The move of the settings of an earlier build, with a power cut at every write |
| `test_serial.py` | All the tools of `tools/` that use the serial port, against a fake radio: noisy line, power cuts, refusals |
| `test_boot_version.py` | `tk11/tools/boot_version.py` and `tk11/tools/boot_connect.py`, against a fake bootloader; the first must never send anything, the second only connection requests |
| `test_flash.py` | `tk11/flash/flash.py`, against fake 6.x and 5.x bootloaders that follow the code of the real ones: each one gets the image that suits it, complete, also when answers get lost, and nothing is sent in case of doubt |
| `test_code_key.py` | `tk11/tools/code_key.py`, the encryption of the 5.x programs, with the official firmware |
| `test_squelch.py` | The factory squelch, with the calibration of two radios, compared with the real function of the official firmware, then with damaged data |
| `test_transmit.py` | Transmitting: a press on PTT on the simulated radio, compared with the real functions of the official firmware, then everything that must not transmit. Compile `Fusion` and `Custom` first |
| `test_front_end.py` | The filters of each band and the protection against transmitting: the real radio driver, compared with the real functions of the official firmware |
| `check_aprs_send.js` | The modem of the local APRS app with the clock and bus of a TK11, followed by an independent receiver. Run it with `node` |
| `check_backlight.js` | The dimmed light of the screen, the interrupt handler of `App/driver/backlight.c` turned into JavaScript: the brightness must stay the same while the radio chips and the flash hold the interrupts up. Run it with `node`, nothing to compile |
| `check_aprs.js` | The APRS receiver of the firmware, its C turned into JavaScript, against a simulated modem: noise, slow main loop, beeps, scan, and the main screen: squelch, sound, dual watch, false ends of transmission. Also nine frames recorded on a real TK11 (`aprs_recorded.json`). Run it with `node`, nothing to compile |
| `test_ram_probe.py` | The machine code that tests the RAM, in a small emulator |
| `test_chirp.py` | The CHIRP driver, with the real modules of CHIRP, against the fake radio; then what the firmware reads when it starts |
| `test_apps.py` | Installation and launch of the local apps on a simulated TK11, crashes, power cuts and startup inside an app. Pass an output folder to save screenshots. |
| `test_pocsag.py` | The local POCSAG RX binary, FSK adapter and interrupt driver with simulated modem data. Run separately with Docker after `./compile-app.sh pocsagrx`. |
| `test_lights.py` | The LED and the light of the screen on a simulated TK11: a minute without a key, the blinking of the sleep, the wake-up |
| `test_multiboot.py` | The slots on a simulated TK11, with a 6.x and a 5.x bootloader: start of a slot, damaged and foreign data, power cuts, update over the cable. With `--full`, a power cut in every single change of the flash, in about ten minutes |
| `test_multiconfig.py` | The configs on the same radio: menus SetCfg and CpyCfg, power cuts (all of them with `--full`), foreign data |
| `test_slots.py` | `tk11/tools/slots.py` with the same radio: the last firmware goes into slot 1 and starts from it; noisy line, late answers, interruption, refusals |
| `emulator.py`, `sources/radio.c` | The simulated TK11: the whole firmware and the real code of the apps, in the ARM emulator of Docker, with a simulated flash, screen, keypad, cable and clock |
| `common.py`, `sources/` | Compilation, fake radio (`sim.c`), fake flash (`alloc.c`, `move.c`), start of the firmware (`startup.c`), fake registers |
| `chirp_app.py` | Loads the modules of CHIRP from the installed application |

The fake radio runs the real `uart.c`, `py25q16.c` and `ramprobe.c` of the firmware,
with the latest full dump as its flash. The tests need `clang`,
`arm-none-eabi-objdump`, a compiled firmware, and the two private dumps. `test_chirp.py`
also needs CHIRP in `/Applications`, and the driver in the folder `uv-k1-k5v3-chirp-driver`
next to this project. The overlay, slot and config tests need Docker. Run
`./compile-app.sh` here first for the app tests. Add `./compile-app.sh fm` to
exercise the optional FM capability check. To run the main suite:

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

## What is not here

- The throwaway scripts that edited the code or the page once: their result is in the
  project.
- The notes of fagci and the kit of the manufacturer: see
  [fagci/tk11-fw](https://github.com/fagci/tk11-fw).
