# How the TK11 transmits

What the official firmware 5.00.19 does to transmit, and how [this port](#how-this-port-transmits) does the same.
The preset `Fusion` transmits, within limits; `Custom` only receives (`ENABLE_RX_ONLY`).

In short: the TK11 transmits like the UV-K1. One chip, the BK4829, does everything, with the same
sequence and the same waits. What differs is the band switches, spread over two chips, and the
factory values for the power.

## How it was found

By reading the disassembled official firmware, whose debug messages name its variables
(`u8PowLevelValue`, `u8PaGainValue`, `u8FreqBandTxEnable`...), then by running its real functions in
an ARM emulator, with the calibration of two radios, and noting every write:

```bash
tk11/flash/.venv/bin/python tk11/archive/analysis/factory_transmit.py tk11/archive/dumps/tk11-flash-<date>.bin
```

Add `--log` for the complete sequence, and frequencies in MHz to choose them.

## Band switches: `REG_33` of the two chips

GPIO `n` of a chip is bit `6 - n` of `REG_33`, as on the UV-K1 (`0x40 >> Pin`):

| Bit | 6 | 5 | 4 | 3 | 2 | 1 | 0 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| BK4829 | `430_RF1` | **`5T_EN`** | `5R_EN` | `RF_5UC` | `RF_5VC` | `150_RF1` | `CDCSS` |
| BK4819N | `50RC` | `600RC` | `RF_30EN` | `800RC` | `SW/MW` | `150_RF2` | `430_RF2` |

The names come from the notes of the CECHWN firmware, which number the bits the other way round. With
the order above, and only with it, each name fits the frequencies where the official firmware uses it:

| MHz | Receive, VFO A | Transmit |
| --- | --- | --- |
| up to 1.8 | `8010` `5R_EN` + `8014` `RF_30EN SW/MW` | never |
| 1.8 - 18 | `8010` `5R_EN` + `8010` `RF_30EN` | never |
| 18 - 32 | `8010` `5R_EN` + `8040` `50RC` | `8020` `5T_EN` + `8050` `50RC RF_30EN` |
| 32 - 76 | `8010` `5R_EN` + `8040` `50RC` | `8020` `5T_EN` + `8040` `50RC` |
| 76 - 280 | `8016` `5R_EN RF_5VC 150_RF1` + `8000` | `8024` `5T_EN RF_5VC` + `8000` |
| 280 - 580 | `8058` `5R_EN RF_5UC 430_RF1` + `8000` | `8028` `5T_EN RF_5UC` + `8000` |
| 580 - 760 | `8010` `5R_EN` + `8028` `600RC 800RC` | never |
| 760 and above | `8010` `5R_EN` + `8008` `800RC` | never |

The first value is for the BK4829, the second for the BK4819N. VFO B receives with the BK4819N, and
`150_RF2` or `430_RF2`. For VFO A the BK4829 receives in all the bands, and the BK4819N switches its filters
even when it sleeps. While it searches for an unknown frequency, the official firmware tries `50RC`, `430_RF1` and
`150_RF1` in turn, 1.28 s each.

### In Fusion

Fusion followed the other order until 2026-12-29: above 18 MHz no filter of either chip was on, and the
protection against `5T_EN` cleared the bit of `150_RF1` instead. Nothing ever set `5T_EN`.

`App/driver/bk4829.c` now asks what the table says for VFO A, frequency search included, and
`BK4819_WriteRegister()` blocks the right bit. `tk11/archive/tests/test_front_end.py` compares it with the real functions of the
official firmware. How much better it receives has to be judged on a radio.

While the [receive converter](tk11-factory-data.md#uhf-reception) is active,
RX0 may be tuned inside a calibrated transmit band. For instance, reception
at 600 MHz puts RX0 at 150 MHz. The driver revokes transmit permission before
tuning the converter and keeps the PA disabled while conversion is selected,
including during sleep. The allowed transmit bands are unchanged.

### PTT and the serial port

The main screen and overlay key reader ignore a manual PTT during serial
configuration (six seconds after the last configuration command). A burst
of two bytes within about 40 ms, at least one nonzero, also blocks manual PTT
until roughly 200 ms after the last byte. The button must be released after
the guard expires. This covers OnePush too. A serial configuration session
also prevents an app from starting a transmission.

A single zero byte can accompany a real press. A continuous low level with
no identifiable traffic can still look like PTT. This guard cannot detect a
cable by itself. On hardware, check both buttons, OnePush, connection and
disconnection of the cable, CHIRP and sustained viewer traffic. Check that a
held button cannot start TX as the session times out.

## Sequence

At 145.5 MHz, high power, FM:

| Step | Writes |
| --- | --- |
| Speaker off, receive supply off | pin C11 = 0, `REG_33` without `5R_EN` |
| Bandwidth, microphone gain, frequency | `REG_43`, `REG_7D`, `REG_38`, `REG_39` |
| Chip in transmit mode, no power yet | `REG_36` = 0, `REG_37` = `9D1F`, `REG_52` = `028F`, `REG_30` = 0 then `C1FE` |
| Wait 10 ms | |
| Band switches, then transmit supply | `REG_33` of both chips, then `5T_EN` |
| Wait 5 ms | |
| Power | `REG_36` = bias, `80`, gain |
| Wait 10 ms, then CTCSS or DCS | `REG_51`, `REG_07` |

To stop: `REG_36` = `0080`, 10 ms, `5T_EN` off, 10 ms.

`5T_EN` is set in one single place of the official firmware.

### The microphone and pin C12

Pin C12 joins the sound output of the processor to the microphone, for the roger beeps and the voice messages. The
official firmware makes it an output at start-up, low, and only raises it after it has switched that sound
output on ("Audio Init"). It goes low again at the end.

Fusion did not touch this pin until 2026-12-29. The user then saw the microphone bar, which shows `REG_64` of the
BK4829, jump when PTT is pressed and stay empty after that. This pin was the only difference found with the official firmware:
the registers of the microphone are those of the UV-K1, where the bar works, and the supply that the processor
can give to a microphone is off when the official firmware transmits. So Fusion now drives C12 low too.
Confirmed on a real radio the same day: the bar follows the voice.

## Power: `REG_36`

`(bias << 8) | 0x80 | gain`. Both come from the factory calibration at `0x0A0270`, 16 bytes per band:

- **bias**: three values (bottom, centre, top of the band) for each of the three powers; straight lines in between.
- **gain**: byte 9, the same for the three powers.

| Band, MHz | Bottom, centre, top | Gain |
| --- | --- | --- |
| 18 - 32 | 18, 25, 32 | `00` |
| 32 - 76 | 32, 54, 76 | `1F` |
| 108 - 136 | 108, 122, 136 | `3F` |
| 136 - 174 | 136, **146**, 174 | `3F` |
| 174 - 350 | 174, 262, 350 | `3F` |
| 350 - 400 | 350, 375, 400 | `3F` |
| 400 - 470 | 400, 435, 470 | `3F` |
| 470 - 580 | 470, 525, 580 | `3F` |

136 - 174 and 400 - 470 MHz have uneven values, different on the two radios: they must have been measured one by one.
So do 18 - 76 MHz on the 6.x radio, but the 5.x one mostly has round values there. 108 - 136 and 174 - 400 MHz
have the same round values on both, which look like defaults. Outside these bands the official firmware gives 0.

## Where the official firmware transmits

It only accepts the bands 18 - 32, 32 - 76, and 136 to 580 MHz, each one if its flag at `0x099020` is 1. The air
band, and all that is below 18 or above 580 MHz, is excluded by the code itself, whatever the flags. Byte 8 at
`0x099000` tells whether to use the limits at `0x0990A0`, or those of the program.

| Radio | Flags | Limits | Transmits, MHz |
| --- | --- | --- | --- |
| Bootloader 6.x | set | `0x0990A0` | 25 - 32, 50 - 60, 136 - 174, 350 - 470, 470 - 490 |
| Bootloader 5.x | blank | of the program | 18 - 32, 32 - 76, 136 - 174, 400 - 470: what the program chooses when blank |

## How this port transmits

The option `ENABLE_RX_ONLY` leaves all of it out: off in the preset `Fusion`, on in `Custom`. `tk11/archive/tests/test_transmit.py` presses PTT on a simulated radio, and
compares each write with those of the official functions, for the calibrations of the two radios.

What it takes from the official firmware:

- the band switches, then `5T_EN`; the bias and the gain of its three powers, from the factory calibration;
  the same waits;
- `REG_1F` = `C65A` (charge pump of the PLL), as on the UV-K1. With `ENABLE_RX_ONLY` it stays at `365A`, the value of the first receive-only versions.

Two small differences: at the end, the band switch goes off together with `5T_EN` and not after it; and bits
3 to 5 of `REG_7E`, a filter of the microphone, are 5 as on the UV-K1, in place of 7.

What limits it:

| Where | Limit |
| --- | --- |
| `App/driver/factory.c`, `FACTORY_GetTxPower()` | Only 136 - 174 and 400 - 470 MHz, the bands measured on each radio. The three powers must be in order, the low one from 20 to 80, the gain at most `3F`: a blank calibration does not pass |
| `App/frequencies.c`, `TX_IsRefused()` | Asks it first, then the plan of the menu `F Lock`, unless `TXLock` is off, as on the UV-K1 |
| `App/radio.c` | The time of the menu `TxTOut`, as on the UV-K1. Until 2026-12-29 it was cut at 30 seconds, the bands at 144 - 146 and 430 - 440 MHz, and `TXLock` had no effect: precautions of the first tries, before the power was measured |
| `App/driver/bk4829.c`, `CanTransmit()` | Last line of defence: without a transmission started by PTT or by an app, or tuned elsewhere, the writes to `REG_30`, `REG_33` and `REG_36` lose what makes a signal. The bias never goes above the high power of the factory at this frequency |
| `App/apps/app_overlay.c`, `app_tx_state()` | An app transmits where and when the PTT would: same bands, same `F Lock` and `TXLock`, FM, battery. `TxTOut` does not cut it. If it crashes, the transmission is cut at once. Until 2026-12-29 the apps could not transmit; since then, the APRS app has done so on a real radio |

The levels of the menu `Power` follow the UV-K10 Pro, which has a BK4829 and a similar calibration:

| Level | Bias at 145 MHz | Bias at 435 MHz | Gain at 435 MHz |
| --- | --- | --- | --- |
| LOW 1 | 64 % of the low one | 50 % of the low one | `00` |
| LOW 2 | 74 % | 50 % | `02` |
| LOW 3 | 81 % | 50 % | `04` |
| LOW 4 | 91 % | 75 % | `3F` |
| LOW 5, MID, HIGH | The low, medium and high ones, as the official firmware | The same | `3F` |

The gain is never above the one of the factory, `3F` in both bands. The menu shows < 20, 125, 250 and 500 mW, then 1, 4 and 7 W:
values chosen by the user after the measures below.

Read by the user on a power meter with a 50 ohm load, 2026-12-29, on one radio (which one was not said), rounded:

| Bias, in % of the low one | 145.5 MHz | 433.5 MHz |
| --- | --- | --- |
| 20, 35, 50 | nothing | 0.4 W |
| 70 | the needle starts to move | 0.4 W |
| 76 to 86 | no clear difference between the three levels | 0.75 W at 82 % |
| 100, LOW 5 | 0.8 W | 1 W |
| MID | 4 W | 4 W |
| HIGH | 6.5 W | 6 W |

So the amplifier has a threshold in VHF, near 70 %, and the ratios of the UV-K10 Pro (76 to 87 %) were in the right area.
In UHF 0.4 W come out whatever the bias: what reaches the amplifier goes through it even when it is off.
The levels in the table above were chosen from these figures. At 145.5 MHz they do go up one
after the other, as seen by the user the same day.

At 433.5 MHz the gain was first lowered to `35`, `23` and `18`, which is 5.3, 2.2 and -6.2 dBm at the output of the chip in place
of 7.3 (table "Tx Output Power" of the application note of the BK4819). LOW 1 to LOW 4 still gave the same power. So the stage between the
chip and the amplifier must saturate: the UV-K10 Pro reaches its high power in VHF with a gain of `00`. Lower gains then gave, on the same radio:

| Gain | Output of the chip | Power at 433.5 MHz |
| --- | --- | --- |
| `00` | -24.3 dBm | Low, good for LOW 1 |
| `08` | -14.9 dBm | 0.4 W |
| `10` | -9.4 dBm | 0.4 W |
| `3F`, bias at 75 % | 7.3 dBm | 0.5 W |
| `3F`, bias at 100 %, LOW 5 | 7.3 dBm | 1 W |

So this stage saturates between -24 and -15 dBm. With the steps `03` and `04` (-20.5 and -16.9 dBm),
LOW 2 and LOW 3 were still close to each other, so LOW 2 now has `02`, -22.9 dBm. The user then judged
the levels very good, 2026-12-29. Only one radio was tried, at 145.5 and 433.5 MHz:
elsewhere in the bands these levels may be a little different.

### The amplifier

HTL7G06S011P, an LDMOS transistor of Holto, as on the UV-K10 Pro. From its datasheet, rev. 1.8:

- 11 W at 156 MHz and 10 W at 435 MHz, saturated, for 0.4 W at its input and a 7.2 V supply; 9 V at most;
- no damage with a mismatch of 65:1 at every phase, tried with 8.4 V at 156 MHz: a bad antenna should not break it at once;
- 2.8 °C/W from the chip to its case. How the radio takes the heat away is not known.

### Harmonics of the original firmware

The user took pictures of the spectrum of a TK11 in April 2025, long before this port could transmit. The power level is not known;
the carrier was near 0.2 to 0.3 W. Strongest harmonic: the second one, -35 dBc at 145.5 MHz and -56 dBc at 433.5 MHz.
Fusion remains to be compared with that, with the same instrument.

On the UV-K1, confirming the menu `SetNFM` starts the transmitter for about 25 ms. Not here.

It transmits on a real radio since 2026-12-29, first as a trial preset, `TxTrial`, then in Fusion: at low power only until then, with every level since that day.

## Not known

- The exact power of LOW 1 to 3 and the harmonics of Fusion. No protection against a bad antenna was found in the official
  firmware, but not all the code was read.
- What the official firmware does with a low battery, or when it is hot.
- The deviation: the sound was judged good by ear, not measured. `REG_40` is the one of the official firmware, `3516`.

Next, on a 50 ohm dummy load and a few seconds at a time: a power meter, then a look at the harmonics before any antenna.
