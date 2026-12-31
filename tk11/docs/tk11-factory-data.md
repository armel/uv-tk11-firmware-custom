# Factory data of the TK11

The original firmware keeps its settings, band plan and calibration in the flash
memory, from `0x090000` to `0x0A0FFF`, and its channels just before, from
`0x080000`. This port only ever reads these areas. To save them to a file, see the
[README](../../README.md).

This map was worked out from the flash of **one** radio, with a 6.x bootloader, by looking for
structure in the values. A second one, with a 5.x bootloader, has the same layout, and the same squelch
but for two bytes. Both band plans, at `0x099030` and `0x0990A0`, are blank there. The squelch and the transmit power were then
checked against the code of the original firmware; the rest was not. The channels, the band plan and the HF values were already described
in [fagci/tk11-fw](https://github.com/fagci/tk11-fw/blob/HEAD/docs/tk11-hardware.md).

Everything is little-endian. Frequencies are in units of 10 Hz.

## Overview

| Address | Content | Confidence |
| --- | --- | --- |
| `0x080000` | 999 channels, 64 bytes each: frequency at +0, name at +`0x18` | high |
| `0x090000` | VFO A and VFO B of each of the 13 bands, same format as the channels | high |
| `0x091000` | Band of each channel, one byte each; from the 1000th, one per band | high |
| `0x093000` | Settings, with the two lines of the welcome screen | good |
| `0x095000` | Channel numbers, probably the last ones in use | guess |
| `0x096000` | Scan lists | known |
| `0x099030` | Band plan: 13 start frequencies, 13 end frequencies at `0x099068` | known |
| `0x0990A0` | Another band plan, same format | known |
| `0x0A0000` | Squelch, 13 bands | high |
| `0x0A0138` | Second copy of the squelch, identical on the radio examined | high |
| `0x0A0270` | Transmit power, 8 bands | good |
| `0x0A02F0` | Battery thresholds | high |
| `0x0A0300` | VOX thresholds, first set | high |
| `0x0A0318` | VOX thresholds, second set | high |
| `0x0A0330` | Microphone gains | high |
| `0x0A0338` | Crystal offsets | good |
| `0x0A033C` | Audio gains | good |
| `0x0A0340` | HF intermediate frequency (21.4 MHz) | known |
| `0x0A0350` | 6.0 as a 32-bit float, probably the battery voltage divider | guess |
| `0x0A0358` | Table for 580 to 780 MHz: start, end, oscillator | known |
| `0x0A2280` | 77 bytes, all `01` | unknown |
| `0x0C5000` | Sound, 16 KB: header `5A5A 1234`, size (7680), 16-bit samples, then zeros | good |
| `0x156000` | Start-up logo: header `5A5A 9ABC`, size (1024), 128 x 64 pixels, last line first | certain |
| `0x1FF000` | Signature of the radio: 104 bytes, written by the bootloader, tied to the number of the chip | good |

`tk11/tools/free_sector.py` can save then erase the sectors `0x0A2000` and `0x156000`, and
put them back.

The official firmware 5.00.19 reads the signature at `0x1FF000` when it starts, and again a
little later: AES-128 over the first 104 bytes, keyed by the 6-byte number of the chip and 16
secret bytes of its own, each 32-bit word taken backwards. When the result does not match, it
stops answering. Fusion does not read it. `tk11/archive/analysis/check_signature.py` does the
same calculation on the computer, to tell whether a radio would be accepted, without writing.

The blocks from `0x0A02F0` to `0x0A033F` are laid out like those of the UV-K5
from `0x1F40` to `0x1F8F`: same order, same distances.

## Bands

The band plan and the squelch have the same 13 entries, in this order (MHz):

| # | Band | # | Band | # | Band |
| --- | --- | --- | --- | --- | --- |
| 0 | 0.153 - 1.8 | 5 | 136 - 174 | 10 | 580 - 760 |
| 1 | 1.8 - 18 | 6 | 174 - 350 | 11 | 760 - 1000 |
| 2 | 18 - 32 | 7 | 350 - 400 | 12 | 1000 - 1160 |
| 3 | 32 - 76 | 8 | 400 - 470 | | |
| 4 | 108 - 136 | 9 | 470 - 580 | | |

## Squelch, `0x0A0000`

One record of 24 bytes per band:

| Offset | Type | Content |
| --- | --- | --- |
| 0 | u8, s8 | RSSI to open: base, slope |
| 2 | u8, s8 | RSSI to close |
| 4 | u8, s8 | Noise to open |
| 6 | u8, s8 | Noise to close |
| 8 | u8, s8 | Glitch to open |
| 10 | u8, s8 | Glitch to close |
| 12 | s16, s16, u16 | Unknown (for example 45, -3, 170) |
| 18 | 6 bytes | `FF` or `00` |

    threshold = base + slope * squelch level

This is how this port reads them. The original firmware takes one level less, `slope * (level - 1)`: its level 2 is
our level 1. This port is therefore one step stricter at the same level; it was found good by ear that way.

For example, a base of 95 and a slope of +2 give an opening RSSI of 97 at level 1
and 113 at level 9. Read this way, all bands give usable thresholds at all levels
from 0 to 9: always in range, and always stricter to open than to close.

### Use in this port

`App/driver/factory.c` loads these records at start-up. The limits of the bands are those of the table above, which
the original firmware has in its program too: it does not use the band plan at `0x099030` for the squelch.
`RADIO_ConfigureSquelchAndOutputPower()` takes the thresholds of the band of the
receive frequency, for levels 1 to 9. Level 0 keeps the squelch open.

If any band looks wrong (blank or zeroed flash, threshold out of range, opening
easier than closing), none is used. The squelch then
comes from the calibration of Fusion (logical `0x010000`), as on the UV-K1.
That happened on the 5.x radio examined until this port stopped reading the band plan, blank there: at level 1, the generic
thresholds open with much weaker signals (RSSI 72, instead of 114 from 136 to 174 MHz).

`tk11/archive/tests/test_squelch.py` compares the thresholds with those of the real function of the original firmware, for both radios.
**With valid factory data, changing the squelch values of that calibration with a
computer therefore has no effect.**

These thresholds were found good by ear on both radios. To go
back to the generic ones, set `ENABLE_FEAT_F4HWN_FACTORY_SQUELCH`
to `false` in `CMakePresets.json`.

The factory levels are closer together than the generic ones, and depend on the
band. RSSI / noise / glitch to open:

| Level | Generic | 136 - 174 MHz | 400 - 470 MHz |
| --- | --- | --- | --- |
| 1 | 72 / 59 / 90 | 113 / 52 / 37 | 97 / 52 / 32 |
| 5 | 120 / 38 / 50 | 121 / 40 / 25 | 105 / 40 / 20 |
| 9 | 168 / 18 / 10 | 129 / 28 / 13 | 113 / 28 / 8 |

## Transmit power, `0x0A0270`

This port uses the three powers of the two bands where it transmits. Eight records of 16 bytes, for bands 2 to 9
([how the official firmware uses them](tk11-transmit.md#power-reg_36)):

| Offset | Content |
| --- | --- |
| 0 | Low power, at the bottom, middle and top of the band |
| 3 | Medium power, same three points |
| 6 | High power, same three points |
| 9 | Gain of the power amplifier (`00`, `1F` or `3F`) |
| 10 | `FF` |

The values of 136 - 174 and 400 - 470 MHz are irregular, those of most other
bands are round: only the former look measured on each radio.

## Other values

| Address | Type | Content | In this port |
| --- | --- | --- | --- |
| `0x0A02F0` | 6 x u16 | Battery thresholds in mV: 5000, 6800, 7200, 7600, 8000, 9000, the same on the two radios examined | not read; the curve of `App/helper/battery.c` follows 6800 and 7600 |
| `0x0A0300` | 10 x u16 | VOX opening thresholds | `FACTORY_GetVox`, BK4829 register 0x46 |
| `0x0A0318` | 10 x u16 | VOX closing thresholds | `FACTORY_GetVox`, BK4829 register 0x79 |
| `0x0A0330` | 5 x u8 | Microphone gain, one per level | not used |
| `0x0A0338` | 2 x s16 | Crystal offset of each radio chip, a few units | not used |
| `0x0A033C` | 2 x (u8, u8) | Volume gain and DAC gain of each radio chip | not used |
| `0x0A0340` | u32 | HF intermediate frequency | `App/driver/bk4829.c` |
| `0x0A0358` | 4 rows of 4 x u32 | UHF conversion table | Fixed copy of the four observed oscillator values in `App/driver/bk4829.c` |

No S-meter calibration was found.

## UHF reception

The two local flash backups (5.x and 6.x) have the same four rows. Each
contains the first and last frequency, inclusive, and the local oscillator,
all in units of 10 Hz. The fourth word is erased. The driver uses the known
values so a damaged table cannot select an arbitrary oscillator frequency.

| Requested RF in MHz | RX1 oscillator in MHz | Example | RX0 in MHz |
| --- | --- | --- | --- |
| 580 ≤ RF < 630 | 450 | 600 | 150 |
| 630 ≤ RF < 680 | 500 | 650 | 150 |
| 680 ≤ RF < 730 | 550 | 700 | 150 |
| 730 ≤ RF < 760 | 570 | 750 | 180 |
| RF ≥ 760 | Off | 800 | 800 |

The last row in flash extends up to 780 MHz. The port stops converting at
760 MHz because the original firmware changes filters there. Within each
converted range RX0 follows RF minus the oscillator frequency. The filters
and display follow RF. The same rule applies to the low and high frequency
words written by Spectrum, Spectrum3D and FoxHunt.

The boundary follows the observed filter selection. The actual conversion,
gain and image rejection need measurement. Compare a known signal just below
and above each boundary, especially 760 MHz, then repeat after power save
and a return from Broadcast FM. Check the same signal in the VFO and Spectrum.
