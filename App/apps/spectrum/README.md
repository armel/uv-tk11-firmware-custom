# Spectrum

Paged overlay port of the resident RF spectrum analyser. It requires API
level 5 (paged loading and the radio operations, settled RSSI and RX state
included) and the app pool: its code takes as many 4 KiB pages as it
needs.

The 4 KiB executable overlay is split into a resident root and seven leaves:

1. spectrum curve and peak-hold renderer;
2. cached labels, channel-name lookup and status line;
3. key handling and settings changes (spectrum view);
4. still-frequency RSSI meter and gain menu;
5. still-mode and frequency-input keys, frequency-input screen;
6. start-up (defaults, settings import/load, register backup, radio set-up)
   and exit (settings save, register restore);
7. scan/listen transition paths (restart, peak decision, sweep finish and
   listen measurement).

The root owns the per-measurement scan hot path and the listen countdown.
Large mutable buffers live in the `app_main` stack frame, not in the
executable overlay. The labels and gain tables of leaves 2 and 4 are read-only
assets (102 B, `gen_assets.py`), read when those screens are drawn. Only the
curve leaf is loaded during steady scanning; the text leaf is loaded when a
label changes or the status line is due, in the same render pass. Like the
resident analyser, the app shows no screen saver.

The application imports the former resident Spectrum settings at external
flash address `0x00A148` on its first run, then uses its per-app configuration.
It advertises the `spectrum` shortcut. Fusion on the TK11 finds it in the
installed app headers and opens it with F then 5. The loader applies the
same frequency conversion as the VFO when the app writes the frequency pair.
For example, at 650 MHz the sweep runs around 150 MHz on RX0. This has
been checked in the simulator. Sensitivity still needs a hardware test.

Build and install on the TK11 with

```bash
./compile-app.sh spectrum
tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX build/Apps/Spectrum.app
```

The installer takes any free slot of the app pool. The default Fusion preset
keeps the resident analyser disabled (`ENABLE_SPECTRUM=false`). The shortcut
becomes available when Spectrum is installed.
