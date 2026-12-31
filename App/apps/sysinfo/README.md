# SystemInfo for TK11

With the matching Fusion firmware, open Apps with F then 7 and choose
SystemInfo. Use UP and DOWN to scroll, a digit to jump or EXIT to return.

| Key | Information |
| --- | --- |
| 1 | Firmware edition, version, build date, time and commit |
| 2 | AP8048, Cortex-M3, core clock, overlay ABI and API, uptime |
| 3 | Firmware image, RAM in use and free, flash size and app pool |
| 4 | Battery voltage, percentage and pack capacity |
| 5 | Channels, scan lists, AM/FM, bandwidths and tones |
| 6 | Channels by band, with the air band counted separately |
| 7 | TK11 source repository QR |
| 8 | TK11 wiki QR |

The program and RAM figures use the same linker symbols as Display → SysInf.
The program fits in a 188 KiB slot payload. RAM usage includes the overlay
and stack within the 32 KiB linker budget. SPI flash and app pool figures
show total capacities. The simulator supplies its own image and RAM sizes.

Channel counts come from the firmware's memory service for the current config.
The battery and uptime refresh once a second. Both QR codes use the same
bitmaps as the menu.

Use the TK11 build. It requires APP_CAP_TK11_INFO and never accesses the
PY32 registers used by the UV-K1 app. Chip identity registers, option bytes,
internal temperature and stack watermarks from that model are omitted.
