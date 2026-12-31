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
 * Multiboot and multiconfig: slots M, 1, 2 and configs M, 1, 2.
 *
 * Same functions, slot format and serial messages as on the UV-K1. What differs:
 *
 *  - The program runs in the flash that also holds the slots, at 0x008000. Starting a slot
 *    copies it there, with code in RAM that only calls the ROM of the AP8048.
 *  - Slots hold plain programs on every radio. Those with a 5.x bootloader run an encrypted
 *    program: the copy encrypts it. Before anything is erased, the radio encrypts the program
 *    it is running and compares the result with its flash. If they differ, nothing is done.
 *  - The mark without which the bootloader starts nothing is erased first and written last,
 *    once all the rest was read back. A copy that is cut leaves a radio that waits for the
 *    cable, never one that starts half a program.
 *  - The zones of the slots and configs may hold data of the original firmware. A zone is only
 *    used if it is blank, and the state remembers that it is ours from then on.
 */

#ifndef DRIVER_MB_FLASH_H
#define DRIVER_MB_FLASH_H

#include <stdbool.h>
#include <stdint.h>

#include "driver/flash_layout.h"

#define MB_INT_APP_BASE     LAYOUT_PROGRAM_BASE
#define MB_INT_APP_SIZE     LAYOUT_PROGRAM_SIZE

#define MB_SLOT_COUNT       LAYOUT_SLOT_COUNT   /* slot M, then 1 and 2     */
#define MB_SLOT_BACKUP      0u                  /* slot M: written by the radio itself */
#define MB_BANK_COUNT       LAYOUT_CONFIG_COUNT /* config M, then 1 and 2   */

/* Header of a slot: the first 64 bytes of its header sector, the same as on the UV-K1. */
#define MB_SLOT_MAGIC       0x31424D46u   /* "FMB1" */
#define MB_HDR_VERSION      1u
#define MB_FLAG_COMMITTED   (1u << 0)     /* image written and verified */
#define MB_NAME_LEN         16
#define MB_VERSION_LEN      16

typedef struct {
    uint32_t magic;                       /* MB_SLOT_MAGIC                    */
    uint16_t hdr_version;                 /* MB_HDR_VERSION                   */
    uint16_t flags;                       /* MB_FLAG_COMMITTED, ...           */
    uint32_t image_size;                  /* bytes, <= MB_INT_APP_SIZE        */
    uint32_t image_crc32;                 /* CRC-32 (zlib) over image_size B  */
    char     name[MB_NAME_LEN];           /* human-readable, NUL-terminated   */
    char     fw_version[MB_VERSION_LEN];  /* firmware version string          */
    uint8_t  reserved[16];                /* pad to 64 bytes, future use      */
} mb_slot_header_t;

/* Results, with the values of the UV-K1: the serial port returns them. */
enum {
    MB_OK = 0,
    MB_ERR_MAGIC,        /* no/invalid slot header             */
    MB_ERR_VERSION,      /* header format too new              */
    MB_ERR_NOT_COMMITTED,/* image not marked complete          */
    MB_ERR_SIZE,         /* image_size out of range            */
    MB_ERR_CRC,          /* image CRC32 mismatch               */
    MB_ERR_SPI,          /* flash read, erase or write failed  */
    MB_ERR_SLOT,         /* slot or bank index out of range    */
    MB_ERR_AUTH,         /* write refused: timestamp mismatch  */
    MB_ERR_RAM_LOAD,     /* the copier did not land in the RAM */
    MB_ERR_PROTECTED,    /* the zone holds data that is not ours */
    MB_ERR_MISMATCH      /* not a program for this radio       */
};

/* Reads the header only. */
uint8_t MB_SlotInfo(uint8_t slot, mb_slot_header_t *out_header);

/* Header, checksum of the whole image, and what the bootloader wants in it. */
uint8_t MB_ValidateSlot(uint8_t slot, mb_slot_header_t *out_header, uint32_t *out_crc);

/* Starts a slot, with the config of the same number. Only returns on a refusal, with the
 * running program and the state as they were. progress_line is a 128-byte row of the screen
 * that already shows an empty gauge, or NULL. No overlay app may be running. */
uint8_t MB_RestoreSlot(uint8_t slot, uint8_t *progress_line);

/* For the serial port, slots 1 and 2 only, and not the one that runs. Write: the slot was
 * erased first, and the header comes last. */
uint8_t MB_SlotErase(uint8_t slot);
uint8_t MB_SlotWrite(uint8_t slot, uint32_t offset, const uint8_t *data, uint32_t len);

/* ---- State ---------------------------------------------------------------- */

/* Which slot runs, which config is in use, which zones are ours. Two sectors, written in turn:
 * the previous record stays until the new one was read back. */
#define MB_STATE_MAGIC      0x35504D46u     /* "FMP5": another one with each LAYOUT_VERSION */
#define MB_STATE_STARTING   (1u << 0)       /* the slot is being copied: not started yet */

typedef struct {
    uint32_t magic;         /* MB_STATE_MAGIC                          */
    uint32_t generation;    /* grows by one with each record           */
    uint32_t image_size;    /* of the program that should be running   */
    uint32_t image_crc32;
    uint8_t  firmware_slot;
    uint8_t  slot_inv;      /* ~firmware_slot                          */
    uint8_t  config_bank;
    uint8_t  bank_inv;      /* ~config_bank                            */
    uint16_t zones;         /* bit n: slot n is ours, bit 8 + n: config n */
    uint16_t flags;         /* MB_STATE_STARTING                       */
    uint32_t state_crc32;   /* of everything before it                 */
} mb_state_t;

typedef enum {
    MB_MARK_VALID = 0,
    MB_MARK_MISSING,        /* never written                           */
    MB_MARK_CORRUPT,        /* neither record is right                 */
    MB_MARK_IO,             /* could not be read, or no storage at all */
} mb_mark_status_t;

/* previous (may be NULL) gets the record before the newest, all zero without any. */
mb_mark_status_t MB_ReadActiveState(mb_state_t *state, mb_state_t *previous);

/* Records the program, its slot, the config and the flags. The zones that are ours stay so. */
uint8_t MB_SetActiveState(const mb_state_t *state);
/* Changes the config only. The caller then loads the settings again. */
uint8_t MB_SetActiveBank(uint8_t bank);

/* This address is in the state, or in a slot or config that is ours. */
bool MB_OwnsAddress(uint32_t address);

/* ---- Configs -------------------------------------------------------------- */

/* What PY25Q16_SetBankBase() takes */
uint32_t MB_BankBase(uint8_t bank);

typedef void (*mb_progress_fn)(uint32_t done, uint32_t total);

/* Configs 1 and 2: blank again, the next use starts with the values of a reset. */
uint8_t MB_BankErase(uint8_t bank);

/* Copies a config onto another, which must not be the one in use. Cut half-way, it leaves a
 * config that starts with the values of a reset. progress may be NULL. */
uint8_t MB_BankCopy(uint8_t src, uint8_t dst, mb_progress_fn progress);

/* ---- The running program -------------------------------------------------- */

/* The program that runs is the one of this state. */
bool    MB_InternalMatchesState(const mb_state_t *state);

/* The state that says: slot M runs this very program, with config M. */
void    MB_GetInternalState(mb_state_t *state);

/* The state that says: this slot runs, with the config of the same number. False when it
 * holds another program, or none. */
bool    MB_GetSlotState(uint8_t slot, mb_state_t *state);

/* Copies the running program into slot M. progress may be NULL: it is only called once it
 * is sure that the zone is ours. */
uint8_t MB_BackupToSlotM(mb_progress_fn progress);

#endif
