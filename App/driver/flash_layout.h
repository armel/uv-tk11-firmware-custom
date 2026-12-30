/* Copyright 2026 Armel F4HWN
 * https://github.com/armel
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */

/*
 * Flash layout of the TK11 (2 MB, 4 KB sectors), by physical address.
 *
 * Adapted from the UV-K1 (driver/mb_flash.h there): same functions, other
 * addresses, because this flash also holds the bootloader, the running program and
 * the data of the original firmware. Slots and configs are named M (main), 1, 2, 3
 * and 4, and follow each other in that order: slots, then configs, then the overlay apps.
 *
 *   0x000000  bootloader                                        32 KB  never touch
 *   0x008000  running firmware                                 112 KB
 *   0x024000  unused, erased by every update over the cable    368 KB
 *   0x080000  original firmware: channels, settings, factory   132 KB  only read
 *   0x0A1000  left alone, next to the factory data              60 KB
 *   0x0B0000  directory of the settings                          4 KB  in use
 *   0x0B1000  calibration, boot logo                             8 KB  in use
 *   0x0B3000  multiboot state A and B                            8 KB  in use
 *   0x0B5000  transaction workspace (AirCopy, app updates)       4 KB  reserved
 *   0x0B6000  assets of slots M, 1, 2, 3, 4: 12 KB each         60 KB  reserved
 *   0x0C5000  original firmware: sound                          16 KB  never touch
 *   0x0C9000  RX/TX log                                         32 KB  reserved
 *   0x0D1000  APRS RX log                                        8 KB  in use
 *   0x0D3000  slots M, 1, 2, 3, 4: 116 KB each                 580 KB  in use
 *   0x164000  configs M, 1, 2, 3, 4: 44 KB each                220 KB  in use
 *   0x19B000  overlay apps: 96 pages of 4 KB                   384 KB  in use
 *   0x1FB000  journal of the overlay apps                        4 KB  in use
 *   0x1FC000  settings of other firmware; the bootloader        16 KB  never touch
 *             writes 0x1FF000 itself (message 502)
 *
 * The reserved zones keep a place for functions of the UV-K1 that are not ported yet.
 *
 * What decides the layout:
 *
 * - The bootloader erases 0x008000-0x07FFFF as soon as it receives the first block
 *   of an update. Nothing that must last goes there, not even slot M: the slots
 *   would not follow each other.
 * - A firmware runs in place, at 0x008000 only. Starting a slot means copying it
 *   there, from code in RAM (mb_flash.c): the flash cannot run a program while it is
 *   written. A power cut at that moment leaves the bootloader, and an update to redo.
 * - The original firmware keeps its logo at 0x156000, inside slot 4: on a radio that
 *   still has it, tk11/tools/free_sector.py must free it before slot 4 can be used. Once
 *   slot 4 is in use, py25q16.c no longer lets that tool touch it.
 * - Pages of the app pool need not follow each other. The pool is therefore the
 *   zone that can do without a sector, when one of those meant for the settings is
 *   not blank.
 *
 * Earlier builds put the settings right after the directory, at 0x0B1000-0x0BDFFF, or
 * in any blank sector. The driver (py25q16.c) moves them to their place when the radio
 * starts. A sector stays where it is, listed in the directory, as long as its place
 * holds something else.
 *
 * The original firmware may have left data anywhere. Before a zone is used for the
 * first time on a radio, each of its sectors must be blank, or hold something this
 * firmware recognizes as its own. For the slots and the configs, the multiboot state then
 * remembers which zones are ours.
 *
 * Plain numbers: tk11/archive/tests/test_layout.py reads them, and checks that the linker
 * script, the tools and tk11/docs/tk11-memory.html agree.
 */

#ifndef DRIVER_FLASH_LAYOUT_H
#define DRIVER_FLASH_LAYOUT_H

#define LAYOUT_SECTOR_SIZE          0x001000u
#define LAYOUT_FLASH_SIZE           0x200000u

/* Running firmware. The limit is what fits in a slot; also in Core/ap8048.ld,
 * compile-firmware.sh and cmake/check_image.py. */
#define LAYOUT_PROGRAM_BASE         0x008000u
#define LAYOUT_PROGRAM_SIZE         0x01C000u
#define LAYOUT_PROGRAM_AREA_END     0x080000u   /* erased by an update up to here */

/* Data of the original firmware */
#define LAYOUT_STOCK_BASE           0x080000u
#define LAYOUT_STOCK_SIZE           0x021000u
#define LAYOUT_STOCK_SOUND_BASE     0x0C5000u
#define LAYOUT_STOCK_SOUND_SIZE     0x004000u
#define LAYOUT_OTHERS_BASE          0x1FC000u
#define LAYOUT_OTHERS_SIZE          0x004000u

/* Shared by all slots and configs */
#define LAYOUT_DIRECTORY_BASE       0x0B0000u
#define LAYOUT_DIRECTORY_SIZE       0x001000u
#define LAYOUT_CALIBRATION_BASE     0x0B1000u   /* then the boot logo */
#define LAYOUT_CALIBRATION_SIZE     0x002000u
#define LAYOUT_MB_STATE_BASE        0x0B3000u   /* 2 sectors, written in turn */
#define LAYOUT_MB_STATE_SIZE        0x002000u
#define LAYOUT_WORKSPACE_BASE       0x0B5000u
#define LAYOUT_WORKSPACE_SIZE       0x001000u
#define LAYOUT_RXTX_LOG_BASE        0x0C9000u
#define LAYOUT_RXTX_LOG_SIZE        0x008000u
#define LAYOUT_APRS_LOG_BASE        0x0D1000u
#define LAYOUT_APRS_LOG_SIZE        0x002000u

/* Multiconfig: n is 0 for config M, then 1 to 4. A config is what Fusion addresses
 * below 0x00B000: 11 sectors, all in use, with some 9 KB still free inside the last
 * three (64 KB on the UV-K1). */
#define LAYOUT_CONFIG_COUNT         5u
#define LAYOUT_CONFIG_SIZE          0x00B000u
#define LAYOUT_CONFIGS_BASE         0x164000u
#define LAYOUT_CONFIGS_SIZE         0x037000u
#define LAYOUT_CONFIG_BASE(n)       (LAYOUT_CONFIGS_BASE + (n) * LAYOUT_CONFIG_SIZE)

/* Overlay apps: page n, from 0 to 95, at LAYOUT_APP_POOL_BASE + n * 4 KB. The journal
 * remembers the app in which the radio was switched off, and its settings (on the
 * UV-K1, a security register of the flash, which the AP8048 gives no access to). */
#define LAYOUT_APP_POOL_BASE        0x19B000u
#define LAYOUT_APP_POOL_SIZE        0x060000u
#define LAYOUT_APP_JOURNAL_BASE     0x1FB000u
#define LAYOUT_APP_JOURNAL_SIZE     0x001000u

/* Multiboot: n is 0 for slot M, then 1 to 4. A slot is a header sector, then the
 * image. Its assets (fonts, texts...) are in a zone of their own, as on the UV-K1. */
#define LAYOUT_SLOT_COUNT           5u
#define LAYOUT_SLOT_SIZE            0x01D000u
#define LAYOUT_SLOT_IMAGE_OFFSET    0x001000u
#define LAYOUT_SLOTS_BASE           0x0D3000u
#define LAYOUT_SLOTS_SIZE           0x091000u
#define LAYOUT_SLOT_BASE(n)         (LAYOUT_SLOTS_BASE + (n) * LAYOUT_SLOT_SIZE)
#define LAYOUT_ASSET_SIZE           0x003000u
#define LAYOUT_ASSETS_BASE          0x0B6000u
#define LAYOUT_ASSETS_SIZE          0x00F000u
#define LAYOUT_ASSET_BASE(n)        (LAYOUT_ASSETS_BASE + (n) * LAYOUT_ASSET_SIZE)

/* Each zone ends where the next one starts */
#define LAYOUT_FOLLOWS(next, zone) \
    _Static_assert(LAYOUT_##next##_BASE == LAYOUT_##zone##_BASE + LAYOUT_##zone##_SIZE, #next " after " #zone)

LAYOUT_FOLLOWS(CALIBRATION, DIRECTORY);
LAYOUT_FOLLOWS(MB_STATE,    CALIBRATION);
LAYOUT_FOLLOWS(WORKSPACE,   MB_STATE);
LAYOUT_FOLLOWS(ASSETS,      WORKSPACE);
LAYOUT_FOLLOWS(STOCK_SOUND, ASSETS);
LAYOUT_FOLLOWS(RXTX_LOG,    STOCK_SOUND);
LAYOUT_FOLLOWS(APRS_LOG,    RXTX_LOG);
LAYOUT_FOLLOWS(SLOTS,       APRS_LOG);
LAYOUT_FOLLOWS(CONFIGS,     SLOTS);
LAYOUT_FOLLOWS(APP_POOL,    CONFIGS);
LAYOUT_FOLLOWS(APP_JOURNAL, APP_POOL);
LAYOUT_FOLLOWS(OTHERS,      APP_JOURNAL);
_Static_assert(LAYOUT_CONFIGS_SIZE == LAYOUT_CONFIG_COUNT * LAYOUT_CONFIG_SIZE, "configs M to 4");
_Static_assert(LAYOUT_SLOTS_SIZE == LAYOUT_SLOT_COUNT * LAYOUT_SLOT_SIZE, "slots M to 4");
_Static_assert(LAYOUT_ASSETS_SIZE == LAYOUT_SLOT_COUNT * LAYOUT_ASSET_SIZE, "assets M to 4");
_Static_assert(LAYOUT_SLOT_IMAGE_OFFSET + LAYOUT_PROGRAM_SIZE == LAYOUT_SLOT_SIZE, "the image fills the slot");

#endif
