# APRS Raw

With AprsRx on, a TK11 decoded about two APRS frames out of three (one tester, 2026-12-29). Where did the third one
go? Part of the answer is [below](#measured). This small overlay app decodes nothing: it draws the bits that the modem gives, one dot each, and the computer
reads them from the screen, through the cable. It is a trial, and it never transmits.

Two things would lose that many, on simulated frames. Neither was the cause (`check_raw.py`):

| What is wrong | Frames read, out of 120 |
| --- | --- |
| Nothing | 120 |
| One of the two tones comes out 0.67 bit too short | 80 |
| The same, 0.3 bit, and the clock of the sender 0.1 % off | 39 |

The first one is known on a chip of the same family: its modem gives a tone one bit too short, at one sample a bit
([blowfang](https://github.com/baitisj/blowfang/blob/main/docs/k6-aprs-clock.md)). `Fusion` reads two samples a bit.

| Setting | `REG_58` | Rate | Sync word | |
| --- | --- | --- | --- | --- |
| A | `3FC3` | 2400 | `FFFC` | As `Fusion`. Every other transmission |
| B | `00E9` | 4800 | `AAAA` | The plain FSK receiver, as a sampler of the audio |
| C | `3FC3` | 4800 | `FFFE` | As A, four samples a bit |

## Use

```bash
tk11/archive/apps/aprsraw/build.sh
```

```bash
tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX build/Apps/APRSRaw.app
```

1. Tune the TK11 to a free frequency, in FM. F then 7, `APRS Raw`.
2. Start the recording:

   ```bash
   tk11/flash/.venv/bin/python tk11/tools/screen.py -p /dev/cu.usbserial-XXXX --record
   ```

3. Send twenty APRS frames from another radio, one every four seconds. Each gives a screen full of dots.
4. Press Enter in the terminal.

Keys: UP/DOWN stay on one setting, `0` take them in turn again, `1` speaker, EXIT quit.

```bash
python3 tk11/archive/apps/aprsraw/read_raw.py tk11/archive/outputs/<date>-screens.txt --runs
```

For each transmission: whether `Fusion` would read it, whether it is read when the lengths of the tones are corrected,
and with `--runs` these lengths.

## Measured

On a real TK11, 2026-12-29, the same frame sent again and again, -24.5 dBm (`20261229-233128-screens.txt`):

| Setting | Transmissions | Read | |
| --- | --- | --- | --- |
| A, as `Fusion` | 10 | 9 | **Not one wrong bit** in the 561 of each of the nine |
| B | 5 | 0 | The sync word never comes |
| C | 4 | 0 | One constant tone: this mode does not work at 4800 bauds |

So the modem is good, and the tones have the right length. The tenth frame of A has 72 wrong bits, all in the first word of each
read of four, 17 times out of 17. That word is the right one of 8 words later:

- The FIFO holds 8 words. The modem writes them round and round, over the old ones if nobody has read them.
- Its flag "almost full" comes every 4 words, 27 ms. If the program looks away for longer, two flags make one. The program
  then reads 4 words, and 4 stay there until the next listening.
- This app looks at the modem every millisecond or two. So for the first word to be wrong each time, **the flag must come
  after the fifth word, not the fourth**. A sync word is then followed by 33 ms without a flag, and a flag not read within
  27 ms has already cost a word.

**A first correction made it worse on the radio, and was withdrawn** (2026-12-29). It counted the time from the sync word,
took the first flag for a missed one after 29 ms, and read 4 words too many: the rest of the listening was out of step.
It had been checked on a simulated modem whose flag came after the fourth word, and that model was wrong. With the flag
after the fifth, `check_aprs.js` gives the same: 65 of 90 recorded frames with the correction, 90 of 90 without.

Supposed, not measured: that reading an empty FIFO moves on in it. The correction loses that many only then.

Not known: how long the main screen really looks away, and how many frames a radio reads now that the squelch is
corrected.

The first recording of that day, `20261229-232953-screens.txt`, holds no APRS: one constant tone.
