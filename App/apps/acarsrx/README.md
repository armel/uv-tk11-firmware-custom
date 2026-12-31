# ACARS RX for TK11 Fusion

Experimental receiver for classic VHF ACARS. The transmitter modulates
the amplitude of the carrier with a 2400 bit/s MSK signal. The TK11
samples the upper byte of BK4829 register 0x62 at 12 kHz and looks for
that signal in the changes in level. The decoder uses no audio output.

The app temporarily sets the chip to FM with the wide filter, disabling
the chip's AM demodulator. This was the default in version 0.4. With this
setting, a real TK11 decoded Flipper Zero test signals at 433.650 MHz
(2026-12-31). We have yet to verify whether register 0x62 tracks the
envelope of an aircraft transmission well enough to decode it.

## Install

From the project root, substitute the serial port of the radio. Disconnect
UV Studio Live first and leave any running overlay.

```sh
./compile-app.sh acarsrx
tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX build/Apps/ACARSRX.app
```

Fusion supplies the radio and record log services at API level 5. The TK11
build requires the TK11 capability. It replaces a UV-K1 app named ACARS RX
if one was installed. Reinstalling an app erases its message log.

## Use

Select the frequency on the main screen. You can leave the VFO in AM.
Open **F, 7, ACARS RX**. The app configures the receiver automatically,
mutes the speaker and leaves the saved VFO alone. Fusion restores the
receiver settings on EXIT.

| Key | Action |
|---|---|
| 1 | Show or hide diagnostics after the first valid block. |
| UP / DOWN | Scroll through text, then browse earlier or later messages. |
| * | Switch between the normal and compact views. The view is saved. |
| F | Switch between decoded and raw payload views. |
| 2 | Erase the message history and clear the counters. |
| EXIT | Flush pending messages and leave. |

The counters start at zero on launch. **RX** counts accepted blocks and
**FIX** counts the subset repaired before acceptance. The level in dBm
belongs to the message on screen. The history can display a previous
message even when no new frame has arrived.

The diagnostic line shows the peak-to-peak range of the level readings
(`PP`), headers (`SYN`), failed checksums (`CRC`) and uncorrectable blocks
with parity errors (`PAR`). These counters cannot count a signal that failed
to reach header sync.

## Bench check

Tune the TK11 to **433.650 MHz** and open ACARS RX. Play the
[UV-K1 Flipper files](test/flipper/) with a short gap between files.
Each valid file should add one to RX.

| File | Expected observation |
|---|---|
| `acars_basic.sub` | Text includes `FLIPPER ZERO ACARS TEST`. |
| `acars_long.sub` | The text scrolls across several rows. |
| `acars_h1_arinc.sub` | Label H1 and a payload containing `#M1B/B6`. |
| `acars_etb.sub` | Accept an ETB-terminated block. |
| `acars_repair.sub` | RX and FIX both increase. |
| `acars_badcrc.sub` | CRC increases if the header and body are received intact. RX and history stay unchanged. |

The files switch a carrier fully on and off and use an extended pre-key.
They do not measure performance with a normally modulated VHF signal.

## Implementation and tests

The 12 kHz sampling loop gives five readings per bit. A complex 1800 Hz
mixer and ten-sample half-sine filter feed the UV-K1 carrier and timing
loops. The decoder checks SYN SYN SOH in either polarity, odd parity and
the 16-bit BCS. It tries corrections in at most two parity-marked bytes
and accepts a repair only when the BCS passes. The log uses two 4 KiB
sectors. Together with the header and code, this takes four pages.

Run `App/apps/acarsrx/test/check.sh` from the project root with a C compiler
and Python 3. It feeds the actual app ideal register samples from the six
RAW files at 20 offsets, both polarities and both display sizes. The same tests
run again with half-sines between the recorded zero crossings, a range of
12 register counts and a 16-byte pre-key. The two sets cover 960 cases.
The test also checks constant input, cycle clock wrap, diagnostics and
history across a simulated reload. It verifies that pressing 4 or 5 leaves
the receiver configuration alone. It does not model the radio's AGC.
