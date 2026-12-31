# FlashMap for TK11

Use the TK11 version with Fusion and flash layout 2. Open Apps with F then 7.
Each card shows a physical range of the 2 MiB flash. The app reads the two
multiboot records to mark the active slot and config. The ranges show their
assigned places, even if a sector of config M currently lives elsewhere.
App headers occupy the first 96 pages of the 129-page pool. A page without
a header may hold code or data. An empty header does not prove a sector is free.

| Key | Map | Dump of the top card |
| --- | --- | --- |
| UP / DOWN | Scroll | Previous / next page |
| F then UP / DOWN | First / last card | First / last page |
| MENU | Open the hex dump | Close |
| * | | Switch between hex and text |
| EXIT | Quit | Close |
| 0 through 9 | Jump to a section | Jump to tenths of the range |

On the map, 1 goes to the bootloader, 2 to the factory data, 3 to the
directory, 4 to multiboot state and 5 to the RF log. Use 6 for firmware slots,
7 for configs, 8 for app headers, 9 for the rest of the pool and 0 for the
app journal.

The app only requests physical reads through `flash_ctl`. The loader requires
`APP_CAP_TK11` and `APP_CAP_TK11_MAP2`. The UV-K1 version requires different
hardware and the TK11 loader continues to refuse it.
