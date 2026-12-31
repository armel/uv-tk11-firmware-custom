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
 * the data of the original firmware. Slots and configs are named M (main), 1 and 2, and
 * follow each other in that order: slots, then configs, then the overlay apps.
 *
 *   0x000000  bootloader                                        32 KB  never touch
 *   0x008000  running firmware                                 188 KB
 *   0x037000  unused, erased by every update over the cable    292 KB
 *   0x080000  original firmware: channels, settings, factory   132 KB  only read
 *   0x0A1000  left alone, next to the factory data              60 KB
 *   0x0B0000  directory of the settings                          4 KB  in use
 *   0x0B1000  calibration, boot logo                             8 KB  in use
 *   0x0B3000  multiboot state A and B                            8 KB  in use
 *   0x0B5000  RX/TX log                                         32 KB  reserved
 *   0x0BD000  APRS RX log                                        8 KB  in use
 *   0x0BF000  transaction workspace (AirCopy, app updates)       4 KB  reserved
 *   0x0C0000  free                                              20 KB
 *   0x0C5000  original firmware: sound                          16 KB  never touch
 *   0x0C9000  slots M, 1, 2: 192 KB each                       576 KB  in use
 *   0x159000  configs M, 1, 2: 44 KB each                      132 KB  in use
 *   0x17A000  overlay apps: 129 pages of 4 KB                  516 KB  in use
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
 * - The program runs from this flash, not from a small one of its own as on the UV-K1:
 *   it keeps its fonts and texts, and needs no asset pack beside it.
 * - The original firmware keeps its logo at 0x156000, inside slot 2: on a radio that
 *   still has it, tk11/tools/free_sector.py must free it before slot 2 can be used. Once
 *   slot 2 is in use, py25q16.c no longer lets that tool touch it.
 * - Pages of the app pool need not follow each other. The pool is therefore the
 *   zone that can do without a sector, when one of those meant for the settings is
 *   not blank.
 *
 * The driver (py25q16.c) moves the settings to their place when the radio starts, if they
 * are elsewhere. A sector stays where it is, listed in the directory, as long as its place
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

/* One more each time a zone moves or changes size, with MB_STATE_MAGIC (mb_flash.h). The
 * image carries this text and the radio gives the number to the computer: the tools then
 * refuse a firmware or a radio that has another layout. 1 was never published: 5 slots of
 * 112 KB, 5 configs, 96 app pages. */
#define LAYOUT_VERSION              2
#define LAYOUT_TEXT_(n)             #n
#define LAYOUT_TEXT(n)              LAYOUT_TEXT_(n)
#define LAYOUT_MARK                 "F4HWN TK11 LAYOUT " LAYOUT_TEXT(LAYOUT_VERSION)

#define LAYOUT_SECTOR_SIZE          0x001000u
#define LAYOUT_FLASH_SIZE           0x200000u

/* Running firmware. The limit is what fits in a slot; also in Core/ap8048.ld,
 * compile-firmware.sh and cmake/check_image.py. */
#define LAYOUT_PROGRAM_BASE         0x008000u
#define LAYOUT_PROGRAM_SIZE         0x02F000u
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
#define LAYOUT_RXTX_LOG_BASE        0x0B5000u
#define LAYOUT_RXTX_LOG_SIZE        0x008000u
#define LAYOUT_APRS_LOG_BASE        0x0BD000u
#define LAYOUT_APRS_LOG_SIZE        0x002000u
#define LAYOUT_WORKSPACE_BASE       0x0BF000u
#define LAYOUT_WORKSPACE_SIZE       0x001000u
#define LAYOUT_FREE_BASE            0x0C0000u
#define LAYOUT_FREE_SIZE            0x005000u

/* Multiboot: n is 0 for slot M, then 1 and 2. A slot is a header sector, then the image. */
#define LAYOUT_SLOT_COUNT           3u
#define LAYOUT_SLOT_SIZE            0x030000u
#define LAYOUT_SLOT_IMAGE_OFFSET    0x001000u
#define LAYOUT_SLOTS_BASE           0x0C9000u
#define LAYOUT_SLOTS_SIZE           0x090000u
#define LAYOUT_SLOT_BASE(n)         (LAYOUT_SLOTS_BASE + (n) * LAYOUT_SLOT_SIZE)

/* Multiconfig: n is 0 for config M, then 1 and 2. A config is what Fusion addresses
 * below 0x00B000: 11 sectors, all in use, with some 9 KB still free inside the last
 * three (64 KB on the UV-K1). */
#define LAYOUT_CONFIG_COUNT         3u
#define LAYOUT_CONFIG_SIZE          0x00B000u
#define LAYOUT_CONFIGS_BASE         0x159000u
#define LAYOUT_CONFIGS_SIZE         0x021000u
#define LAYOUT_CONFIG_BASE(n)       (LAYOUT_CONFIGS_BASE + (n) * LAYOUT_CONFIG_SIZE)

/* Overlay apps: page n, from 0 to 128, at LAYOUT_APP_POOL_BASE + n * 4 KB. The journal
 * remembers the app in which the radio was switched off, and its settings (on the
 * UV-K1, a security register of the flash, which the AP8048 gives no access to). */
#define LAYOUT_APP_POOL_BASE        0x17A000u
#define LAYOUT_APP_POOL_SIZE        0x081000u
#define LAYOUT_APP_JOURNAL_BASE     0x1FB000u
#define LAYOUT_APP_JOURNAL_SIZE     0x001000u

/* Each zone ends where the next one starts */
#define LAYOUT_FOLLOWS(next, zone) \
    _Static_assert(LAYOUT_##next##_BASE == LAYOUT_##zone##_BASE + LAYOUT_##zone##_SIZE, #next " after " #zone)

LAYOUT_FOLLOWS(CALIBRATION, DIRECTORY);
LAYOUT_FOLLOWS(MB_STATE,    CALIBRATION);
LAYOUT_FOLLOWS(RXTX_LOG,    MB_STATE);
LAYOUT_FOLLOWS(APRS_LOG,    RXTX_LOG);
LAYOUT_FOLLOWS(WORKSPACE,   APRS_LOG);
LAYOUT_FOLLOWS(FREE,        WORKSPACE);
LAYOUT_FOLLOWS(STOCK_SOUND, FREE);
LAYOUT_FOLLOWS(SLOTS,       STOCK_SOUND);
LAYOUT_FOLLOWS(CONFIGS,     SLOTS);
LAYOUT_FOLLOWS(APP_POOL,    CONFIGS);
LAYOUT_FOLLOWS(APP_JOURNAL, APP_POOL);
LAYOUT_FOLLOWS(OTHERS,      APP_JOURNAL);
_Static_assert(LAYOUT_CONFIGS_SIZE == LAYOUT_CONFIG_COUNT * LAYOUT_CONFIG_SIZE, "configs M, 1, 2");
_Static_assert(LAYOUT_SLOTS_SIZE == LAYOUT_SLOT_COUNT * LAYOUT_SLOT_SIZE, "slots M, 1, 2");
_Static_assert(LAYOUT_SLOT_IMAGE_OFFSET + LAYOUT_PROGRAM_SIZE == LAYOUT_SLOT_SIZE, "the image fills the slot");

#endif
