# DMA Test for the TK11

Can either AP8048 timer advance a DMA transfer without help from the CPU?
This diagnostic tries the default routing in BASIC mode. The UV-K1 uses
TIM7 to pace DMA writes to a GPIO. The AP80 SDK provides no equivalent
timer request selection in its timer or DMA interface.

## Run on a TK11 with Fusion

Build from the repository root with GNU Arm Embedded and Python 3.
Use a free app slot and the normal Fusion app installer. The example
assumes a free serial port and a radio running Fusion outside an app.

```sh
tk11/archive/apps/dmatest/build.sh
tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX build/Apps/DMATest.app
```

1. Set BLMax to 10 and BLTime to ON so the resident backlight releases TIMER1.
2. Press F then 7 and open **DMA Test**. Press MENU once the screen appears.
3. Record the top line and the three rows. MENU repeats the test. EXIT leaves it.
4. Restore the original backlight settings.

The app uses its own RAM for both ends of each transfer. It never gives
DMA a GPIO address. It uses no radio or flash commands. Fusion itself
handles installation, its app journal and the suspension of background APRS.
The app refuses to access the peripherals if the resident key function is
outside the TK11 firmware area or the CPU is not a Cortex-M3.

## Read the screen

Each column is a DMA channel. OFF arms that channel without a timer.
TIM0 and TIM1 repeat the trial with that timer set to a 1 ms period. The
timer IRQ stays disabled at the NVIC. The app checks pending events by
polling, without issuing DMA requests. Each transfer has eight source words
numbered 1 through 8 and one fixed destination word, initially zero.
The three digits are readings at about 2.5, 5.5 and 8.5 ms.

| Display | Interpretation |
|---|---|
| SW0 OK | A separate software request on channel 0 reached word 8. Channel 1 has no independent positive control here. |
| SW0 FAIL | The reference transfer failed. The timing test is inconclusive. |
| OFF 000, TIMx 258 on the same channel | Consistent with one transfer per tick. Repeat before testing GPIO or continuous operation. |
| 000 in every row | No automatic transfer observed in this configuration. Other modes and undocumented routing remain untested. |
| 888 | The whole block moved before the first sample. This does not demonstrate pacing. |
| T--, E-- or ? | Timer or sampling timeout, DMA bus error or unexpected word. Treat the affected trial as inconclusive. |
| BUSY or TIMER CLOCK OFF | The probe could not borrow the hardware. Check BLMax and BLTime and leave other apps first. |

The routines follow the register layout of the linked `driver.a` and the
AP80 SDK's `dma.h` and `timer.h`. A successful RAM test would still leave
GPIO access, circular operation and continuity during flash writes to test.

## Host checks

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror tk11/archive/apps/dmatest/check.c -o /tmp/check-dma
/tmp/check-dma
```

The host test injects artificial timer events and memory transfers to
exercise the sampling logic, busy checks, error paths and register cleanup.
The normal whole-radio emulator exercises the platform guard because it
runs Fusion at a different address.
