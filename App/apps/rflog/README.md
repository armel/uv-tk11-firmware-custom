# RF Log

RF Log shows the RX/TX log of the firmware: one row per reception or
transmission, newest first. Each row has its number (1 = the newest), the
channel name or the frequency (bold for a transmission), `RX` or `TX` and a
detail. A horizontal line marks a session: a power-on, or `RfLog` switched on.

The **RF LOG** side-key action opens it (shortcut `rflog`). When RF Log is not
installed, the action shows `N/A`.

The firmware logs while `RfLog` (Radio menu) is `ON`; it is `OFF` by default.
The app shows the log and can clear it whatever that setting; `OFF` in its
status bar says nothing new is being logged. Nothing is logged while the app
runs.

| Key | Action |
| --- | --- |
| `UP` / `DOWN` | scroll one row (held: repeat) |
| `F` then `UP` / `DOWN` | first / last row |
| `*` | detail: duration, S-meter peak (RX) or power (TX), lowest battery voltage |
| `MENU` | filter: ALL, RX, TX (the status bar shows it) |
| long `MENU`, twice | clear the log (`CLEAR LOG` / `SURE?`), any other key cancels |
| `EXIT` | quit |

## Storage on the TK11

Fusion shares one history across configs M, 1 and 2. Each config has its own
RfLog switch. A channel name comes from the config that recorded the entry.
The app and K5Viewer show up to 512 recent receptions and transmissions.

The firmware uses eight sectors from `0x0B5000` through `0x0BCFFF`. There are
1024 records of 32 bytes including session markers. When the ring wraps,
the oldest sector is reused. Each record has an RFL1 signature and a CRC.
A separate write commits the record. The reader skips incomplete records.

The overlay uses `rflog_ctl` (API level 5). Only the firmware can claim log
sectors. If any sector holds other data or is in use by the settings, the
Radio menu shows `N/A` and the app shows `LOG UNAVAILABLE`. Both recording
and clearing are blocked to preserve the contents.
