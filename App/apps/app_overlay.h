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
 * Overlay-app loader, from the UV-K1 (App/apps/app_overlay.h there).
 *
 * An app is a self-contained program held in the flash. To run it, the loader checks
 * its header and checksums, copies its code to a 4 KiB zone of the RAM and calls it.
 * It reaches the firmware through app_api_t only. An app that is damaged or meant for
 * another firmware is refused.
 *
 * The API, the format of the .app files and the address of that zone are those of the
 * UV-K1: its Cortex-M0+ code runs as it is on the Cortex-M3 of the TK11. What an app
 * cannot do here:
 *
 *   - touch the registers of the UV-K1's chip: such an app is refused, see
 *     app_needs_k1_chip();
 *   - sample RX audio (af_capture_*): only POCSAG RX gets levels from the
 *     1200 bit/s FSK modem. Other audio apps get silence;
 *   - use APP_CAP_SERIAL, APP_CAP_FLASH_RW or the K1's APP_CAP_SYSINFO.
 *     FlashMap uses a separate read-only service for the TK11.
 *
 * It transmits where and when the PTT would, up to the high power of the factory: tx_state()
 * tells it, and the driver of the radio chip lets nothing else out. TxTOut does not cut it.
 *
 * An app that crashes comes back to the Apps menu, see Core/Src/appcall.S. This is NOT a
 * security sandbox all the same: an app is trusted native code, with full access to the
 * memory and the peripherals. Only install apps you trust.
 *
 * App pool: 129 pages of 4 KiB, page n at LAYOUT_APP_POOL_BASE + n * 4 KiB
 * (driver/flash_layout.h). A page that holds settings of the firmware, which happens
 * when their own place was not free, is never used, nor written:
 * PY25Q16_PoolIsOurs().
 *
 * An app is a header page plus the sectors its page map lists, anywhere in
 * the pool and in any order: nothing is ever moved, so the pool never needs
 * defragmenting. Slot n (0..95) is the app whose header is page n: a slot
 * stays one byte everywhere (App Index order, resume journal, hand-off,
 * shortcuts, config proxy). Any other page, a free slot's header page
 * included, may hold the sectors of an app. A page is free when no app
 * header is in it and no app's page map lists it: the host (UV-Studio,
 * install_app.py) picks the pages and keeps them apart, the firmware only
 * follows the maps (an app a faulty host broke fails its CRCs at launch).
 *
 * Header page layout (slot-relative):
 *
 *   0x000  app_header_t (64 B)
 *   0x040  per-app config staged by cfg_save (16 B)
 *   0x050  name of the app that config belongs to (16 B), kept with the config
 *          when the slot is erased for an update
 *   0x060  zero-based logical App Index order (0xFF until first validation)
 *   0x061  reserved through 0x063
 *   0x064  page map (app_map_t, 132 B), written by the host before the code
 *   0x0E8  reserved through 0x0FF
 *   0x100  packaged assets (API level 2), their first APP_ASSET_MAX bytes;
 *          normally read-only, except for a validated config-proxy target block
 *          and for the screen saved at exit (APP_FLAG_SAVE_SCREEN), which must
 *          both lie in this sector
 *
 * Logical offsets: the storage of an app reads as one span of sectors,
 * sector 0 its header page, sector n (n >= 1) the pool page in its map's
 * entry n - 1. Past the header page come, in this order:
 *
 *   code     C sectors, C = code_size in 4 KiB sectors, from logical 0x1000:
 *            the code (<= 4 KiB, copied into the overlay RAM), or the code
 *            area of a paged app (APP_FLAG_PAGED, see app_leaf_dir_t below)
 *   assets   A sectors: the assets past the first APP_ASSET_MAX bytes
 *   log      L sectors, the APP_FLAG_LOG field: the app's record log (rec_log,
 *            API level 5), written while the app runs, outside every CRC;
 *            erased when the app is installed again
 *
 * The map lists exactly C + A + L pages, APP_MAP_MAX at most: the packer
 * declares the log sectors, the sizes in the header give the rest.
 *
 * Install sequence (host, App/app/uart.c 0x073x; install_app.py does it):
 * erase the slot (APP_SlotErase: config kept), write
 * the map, erase the pages it lists (APP_SlotErasePages), write the code and
 * the assets at their logical offsets (APP_SlotWrite), the 64-byte header
 * last, then validate. Unlike on the UV-K1, erasing a slot also erases the pages its
 * map lists: a page that no app holds and that is not blank is not ours, and the host
 * leaves it alone.
 *
 * Host tooling (APP_SlotErase/Write/Info) touches the external flash only and is
 * never brick-critical; a bad slot is simply refused at launch by the CRC check.
 */

#ifndef APPS_APP_OVERLAY_H
#define APPS_APP_OVERLAY_H

#include <stdint.h>
#include <stdbool.h>
#include "app_api.h"

/* ---- app pool ----
 * Literal values so that tk11/tools/install_app.py can parse them; checked against
 * the flash layout by static asserts in app_overlay.c. */
#define APP_SECTOR_SIZE     0x00001000u   /* page = erase granularity              */
#define APP_POOL_BASE       0x0017A000u   /* page 0                                */
#define APP_POOL_PAGES      129u          /* 516 KiB                               */
#define APP_SLOT_COUNT      96u           /* header pages 0..95                    */
#define APP_CODE_OFFSET     0x00001000u   /* logical: the code starts at sector 1  */
#define APP_MAP_OFFSET      0x00000064u   /* page map, in the header page          */
#define APP_MAP_MAX         64u           /* sectors past the header page, per app */
#define APP_SLOT_READ_MAX   128u          /* largest host read of one slot         */
#define APP_ORDER_OFFSET    0x00000060u   /* logical App Index position, 0-based   */
#define APP_ORDER_NONE      0xFFu         /* no persistent logical position yet    */
/* Physical base of a pool page, and of a slot's header page. */
#define APP_PAGE_BASE(p)  (APP_POOL_BASE + (uint32_t)(p) * APP_SECTOR_SIZE)
#define APP_SLOT_BASE(s)  APP_PAGE_BASE(s)

/* Page map of an app (APP_MAP_OFFSET in its header page). The CRC covers
 * count, reserved and the count pages listed, so a page that merely holds
 * code never passes for a map; every page is below APP_POOL_PAGES, listed
 * once, and never the app's own header page. */
typedef struct {
    uint16_t crc;                     /* low 16 bits of the CRC-32 (zlib)       */
    uint8_t  count;                   /* sectors past the header page           */
    uint8_t  reserved;                /* 0                                      */
    uint16_t page[APP_MAP_MAX];       /* pool page of logical sector n + 1      */
} app_map_t;

/* ---- the RAM an app runs in ----
 * On the UV-K1, the cache of its flash driver, at an address its linker script pins.
 * Same address and same size here, in a zone of its own (Core/ap8048.ld), so that the
 * same .app files run on both radios. The loader checks the address each app was
 * linked at. */
#define APP_OVERLAY_VMA   0x20000280u
#define APP_OVERLAY_MAX   0x00001000u   /* 4 KiB                                 */

/* ---- packaged assets, served read-only to apps by asset_read (API level 2) ----
 * Literal values so pack_app.py can parse them; checked against the slot
 * geometry by static asserts in app_overlay.c. The first APP_ASSET_MAX bytes
 * fill the header page; more (up to asset_size, 64 KiB - 1) go on in asset
 * sectors of their own, past the code. A config-proxy editor may stage one
 * bounded target block in the header page; only the resident loader writes
 * it after exit. */
#define APP_ASSET_OFFSET  0x00000100u   /* assets start in the header sector     */
#define APP_ASSET_MAX     0x00000F00u   /* assets in the header sector           */

/* ---- blob header (64 bytes, little-endian; see App/apps/pack_app.py) ---- */
#define APP_MAGIC         0x31504146u   /* "FAP1"                                */
/* 2: pooled storage, a page map in the header page. A version 1 header (the
 * fixed 8 and 16 KiB slots) is refused: reinstall the app. */
#define APP_HDR_VERSION   2u
#define APP_FLAG_COMMITTED   0x0001u
#define APP_FLAG_SCREEN_SAVER 0x0002u
#define APP_FLAG_EXIT_TO_MAIN 0x0004u   /* leave the Apps menu when the app returns */
/* Keep the screen the app leaves behind: when it returns, the loader copies the
 * display buffers (status line, then the 7 frame lines: one 128x64 screen)
 * over the last APP_SCREEN_SAVE_LEN bytes of its assets and updates asset_crc.
 * The app reserves that block at the end of its assets, reads it back with
 * asset_read at the next launch and fills the buffers before it returns (no
 * blit needed). Firmware older than this flag ignores it: the block then keeps
 * its packaged content. An app update erases the slot, the saved screen too.
 * The block must lie in the header page (asset_size <= APP_ASSET_MAX). */
#define APP_FLAG_SAVE_SCREEN 0x0008u
#define APP_SCREEN_SAVE_LEN  1024u
#define APP_FLAG_SHORTCUT_SHIFT 8u
#define APP_FLAG_SHORTCUT_MASK  0x0F00u
/* Paged app (API level 5): the code area holds a leaf directory, the root and
 * the leaves (app_leaf_dir_t). Needs api_min >= APP_API_LEAVES, so that an
 * older firmware, which ignores this flag, refuses the app (APP_ERR_ABI). */
#define APP_FLAG_PAGED       0x1000u
/* Sectors of record log (rec_log, API level 5) the app keeps past its code and
 * assets, 0 to APP_LOG_SECTORS_MAX: installers give it that many pages. */
#define APP_FLAG_LOG_SHIFT   4u
#define APP_FLAG_LOG_MASK    0x00F0u
#define APP_LOG_SECTORS_MAX  15u
/* 0x2000: free (was APP_FLAG_BIG_SLOT, the fixed big slots). */
/* The app recognises a resident one-shot job before entering its UI and can be
 * called through APP_RunSilentService(). Unknown flags are ignored by older
 * firmware, so the same app remains usable there as an ordinary overlay. */
#define APP_FLAG_SILENT_SERVICE 0x4000u

/* The keypad of this firmware tree, for the asset generators that name keys
 * on screen (the key codes are the same on both radios): 1 on the UV-K10 Pro,
 * whose UP and DOWN keys are LEFT and RIGHT and which has A/B, BAND and V/M;
 * 0 on the UV-K1, with UP and DOWN and the side keys only. */
#define APP_KEYPAD_K10 0u
#define APP_VERSION_LEN   16

/* Shortcut IDs: the value of the header's shortcut field, one per app (the
 * first four predate the IDs, hence their single-bit values).  A firmware that
 * does not know an ID ignores the app's shortcut. */
#define APP_SHORTCUT_FM       0x01u
#define APP_SHORTCUT_FOXHUNT  0x02u
#define APP_SHORTCUT_BEACON   0x04u
#define APP_SHORTCUT_BEAM     0x08u
#define APP_SHORTCUT_TONECALL 0x03u
#define APP_SHORTCUT_SPECTRUM 0x05u
#define APP_SHORTCUT_APRS     0x06u
/* 0x07 is GPS Info on the UV-K10 Pro. */
#define APP_SHORTCUT_RFLOG    0x09u

/* Optional resident facilities an app may require.  Requirements live in the
 * previously reserved header bytes, so app_header_t remains 64 bytes. */
#define APP_CAP_FM            0x00000001u
/* Retired: the v6.0.0 BEAM bridge (resident FSK send/receive).  No longer
 * advertised, so a v6.0.0 Beam.app is refused with APP_ERR_CAP. */
#define APP_CAP_BEAM          0x00000004u
#define APP_CAP_SYSINFO       0x00000008u
/* BEAM channel bridge only (beam_prepare/get/save/draw); the app drives the
 * FSK modem itself through bk_read/bk_write. */
#define APP_CAP_BEAM2         0x00000010u
/* Configuration proxy (app_config_proxy.h), introduced by firmware v6.2.0:
 * an editor app rewrites one bounded asset block of another app. Required by
 * the editor and by its target, whose settings cannot be changed without it;
 * earlier firmware refuses both with APP_ERR_CAP. */
#define APP_CAP_CFG_PROXY     0x00000020u
/* Serial ports (serial_read / serial_write / serial_ctl, API level 3): USB-C
 * and the K-plug UART; serial_ctl reports which ports are available. */
#define APP_CAP_SERIAL        0x00000040u
/* Raw external-Flash service and model-specific sector layout (API level 5). */
#define APP_CAP_FLASH_RW      0x00000080u
/* Physical reads only, on a TK11 with layout 2. Earlier builds lack this service. */
#define APP_CAP_TK11_MAP2     0x40000000u
/* Firmware identity, memory limits and battery for the TK11 SystemInfo app. */
#define APP_CAP_TK11_INFO     0x20000000u
/* TK11 only: the app was built for this radio, and may use its registers or its flash
 * layout. The firmware of the UV-K1 does not know this bit, and refuses the app. */
#define APP_CAP_TK11          0x80000000u

/* Aligned RAM objects; app_overlay.c pins every serialized field offset. */
typedef struct {
    uint32_t magic;                    /* APP_MAGIC                              */
    uint16_t hdr_version;              /* APP_HDR_VERSION                        */
    uint8_t  abi_major;                /* required ABI family                    */
    uint8_t  api_min;                  /* minimum append-only API level          */
    uint32_t code_size;               /* bytes of code, <= APP_OVERLAY_MAX, or
                                         the code area of a paged app          */
    uint32_t code_crc32;              /* CRC-32 (zlib) over code_size bytes     */
    uint16_t entry_off;               /* entry offset within the code (0)       */
    uint16_t flags;                   /* APP_FLAG_COMMITTED, ...                */
    char     name[APP_NAME_LEN];      /* human-readable, NUL-terminated         */
    char     version[APP_VERSION_LEN];/* app version string                     */
    uint32_t link_vma;                /* RAM VMA the code was linked at         */
    uint32_t required_caps;           /* APP_CAP_* required by this app         */
    uint16_t asset_size;              /* bytes from APP_ASSET_OFFSET, 0 = none  */
    uint16_t asset_crc;               /* low 16 bits of the assets' CRC-32      */
} app_header_t;

/* ---- paged apps (APP_FLAG_PAGED, API level 5; App/apps/pack_app.py) ----
 * Code area of a paged app, in this order: this directory, its leaf table
 * (count x app_leaf_t), the root image at root_off, the leaf images.
 * code_size and code_crc32 cover the whole area, which the loader checks in
 * the flash at launch; it then copies the root to the overlay (the link VMA,
 * entry at entry_off) and checks it again in RAM. leaf_load() copies a leaf to
 * the window, at win_off in the overlay past the root and its .bss, where
 * every leaf is linked, and checks its CRC in RAM each time. The code area
 * spans as many sectors as it needs (APP_MAP_MAX with the assets and the log),
 * in pages that need not follow each other. */
#define APP_LEAF_MAGIC    0x32564C46u   /* "FLV2": 32-bit leaf offsets           */
#define APP_LEAF_MAX      64u           /* leaves per app                        */
#define APP_LEAF_NONE     0xFFu         /* no usable leaf in the window          */

typedef struct {
    uint32_t magic;                   /* APP_LEAF_MAGIC                         */
    uint32_t root_crc32;              /* CRC-32 (zlib) of the root image        */
    uint16_t root_off;                /* root image offset in the code area     */
    uint16_t root_size;               /* root bytes, .bss included              */
    uint16_t win_off;                 /* leaf window offset in the overlay      */
    uint16_t win_size;                /* leaf window bytes                      */
    uint8_t  count;                   /* leaves, <= APP_LEAF_MAX                */
    uint8_t  reserved[3];
} app_leaf_dir_t;

typedef struct {
    uint32_t off;                     /* leaf image offset in the code area     */
    uint16_t size;                    /* leaf image bytes, <= win_size          */
    uint16_t reserved;                /* 0                                      */
    uint32_t crc32;                   /* CRC-32 (zlib) of the leaf image        */
} app_leaf_t;

enum {
    APP_OK = 0,
    APP_ERR_SLOT,           /* slot index out of range                */
    APP_ERR_MAGIC,          /* no/invalid header                      */
    APP_ERR_ABI,            /* ABI family/API level mismatch          */
    APP_ERR_NOT_COMMITTED,  /* image not marked complete              */
    APP_ERR_SIZE,           /* code_size or asset_size out of range   */
    APP_ERR_CRC,            /* code or asset CRC mismatch             */
    APP_ERR_VMA,            /* overlay buffer not at the link VMA     */
    APP_ERR_AUTH,           /* host write refused: timestamp mismatch */
    APP_ERR_CAP,            /* required firmware capability missing   */
    APP_CHAIN_ABORTED,      /* runaway hand-off chain stopped safely  */
    APP_ERR_CRASH,          /* TK11: the app crashed, and was stopped */
};

/* Read + validate a slot header (no CRC of the code). */
uint8_t APP_ValidateSlot(uint8_t slot, app_header_t *out_header);

/* Validate, load into the overlay, verify the code CRC, and run the app, then
 * each app it hands off to.  Returns when the last one exits, with its result;
 * APP_CHAIN_ABORTED means a runaway-chain guard stopped the sequence.  The
 * internal flash is never touched while an overlay is executing. */
uint8_t APP_LaunchOverlay(uint8_t slot);
/* Run one APP_FLAG_SILENT_SERVICE app without UI, backlight, resume journal or
 * hand-off chaining. The app obtains its job from its resident service API and
 * must return after that single job. */
uint8_t APP_RunSilentService(uint8_t slot);

/* Once at power-on: read the resume journal (LAYOUT_APP_JOURNAL_BASE) and, when
 * the radio was switched off inside an app, commit the config that app last
 * staged and return its slot, for the boot to launch it again; else 0xFF.
 * Until it has run, launches are not logged. */
uint8_t APP_ResumeOverlay(void);

/* Set when an app staged a VFO or memory selection: the Apps menu then hands
 * back to the main screen and clears it. */
extern bool gAppVfoExit;

/* The slot of the last app APP_LaunchOverlay ran or tried to launch: the app
 * that ended a hand-off chain, or the target that failed.  Its header names
 * the app in an error and holds the APP_FLAG_EXIT_TO_MAIN that applies. */
extern uint8_t gAppLastSlot;

/* Block until no key and no PTT has been down for 100 ms.  Returns true on a
 * long EXIT press meanwhile (the loader then ends a hand-off chain). */
bool    APP_WaitKeyRelease(void);

/* Launch the first installed app advertising this shortcut bit. */
uint8_t APP_LaunchOverlayShortcut(uint8_t shortcut);

/* Cached availability of apps exposed as resident quick actions. */
bool    APP_OverlayShortcutInstalled(uint8_t shortcut);  /* an app holds this shortcut ID */

/* The MyCall station callsign exposed to overlay apps (my_call), with a value
 * an app staged through my_call_set. */
void APP_MyCall(char *buf, uint8_t len);

/* Host-tool slot management (external flash only, never brick-critical).
 * Offsets are logical (see the pool above): a read or a write past the header
 * page goes through the map the slot holds. APP_SlotErase erases the app, and
 * normally preserves the tagged local configuration and the
 * logical order for an app update; APP_SlotErasePages erases the pages the
 * slot's map lists, which the host chose free. The pages an app takes and
 * the App Index order are independent. */
uint8_t APP_SlotInfo(uint8_t slot, app_header_t *out_header);
uint8_t APP_SlotOrder(uint8_t slot);
uint8_t APP_SlotSetOrder(uint8_t slot, uint8_t order);
uint8_t APP_SlotEnsureOrder(uint8_t slot);
uint8_t APP_SlotRead(uint8_t slot, uint32_t offset, void *data, uint16_t len);
uint8_t APP_SlotErase(uint8_t slot, bool preserve_config);
uint8_t APP_SlotErasePages(uint8_t slot);
uint8_t APP_SlotWrite(uint8_t slot, uint32_t offset, const uint8_t *data, uint32_t len);

/* u in decimal at dst, not NUL-terminated; returns the end (the apps'
 * append_u32, also used by the Apps menu). */
char *APP_AppendU32(char *dst, uint32_t u);

/* Change token used by the modal Apps selector.  A completed host install is
 * published after validation; erasing a slot publishes directly. */
uint8_t APP_SlotRevision(void);
void APP_NotifySlotChanged(void);


#endif /* APPS_APP_OVERLAY_H */
