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
 * Settings storage.
 *
 * The application addresses its settings with the memory map of the UV-K1, whose
 * PY25Q16 flash only holds data. On the TK11 the 2 MB flash also contains the
 * running program and data of the original firmware, so this layer maps the few
 * logical sectors in use onto free physical ones.
 */

#ifndef DRIVER_PY25Q16_H
#define DRIVER_PY25Q16_H

#include <stdint.h>
#include <stdbool.h>

/* The sectors of the VFOs and of the settings only have 512 bytes of content. A log of the
 * changes follows, so that a key that saves something does not erase the sector: see
 * LogLoad() in py25q16.c. This room reads as erased, and what is written there is ignored.
 * The log counts only with its header. */
#define PY25Q16_LOG_OFFSET      0x200u
#define PY25Q16_LOG_HEADER      16u

void PY25Q16_Init();
void PY25Q16_ReadBuffer(uint32_t Address, void *pBuffer, uint32_t Size);
void PY25Q16_WriteBuffer(uint32_t Address, const void *pBuffer, uint32_t Size, bool Append);
void PY25Q16_SectorErase(uint32_t Address);

/* Data of the original firmware (settings, band plan, calibration), by physical
 * address. This area is only ever read. False outside of 0x090000-0x0A0FFF, or
 * when the read fails. */
bool PY25Q16_ReadFactory(uint32_t Address, void *pBuffer, uint32_t Size);

/* Any part of the flash, by physical address: bootloader, program, settings.
 * False beyond the end, or when the read fails. */
bool PY25Q16_ReadPhysical(uint32_t Address, void *pBuffer, uint32_t Size);

#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG
/* The logger claims each sector after checking its records. Writes within
 * one page only clear bits. Recycling a sector requires an explicit erase. */
bool PY25Q16_ClaimRfLogSector(uint32_t Address);
bool PY25Q16_ProgramRfLog(uint32_t Address, const void *pBuffer, uint32_t Size);
bool PY25Q16_EraseRfLogSector(uint32_t Address);
#endif

/* Erases, or writes back, a sector that holds something left over (tk11/tools/free_sector.py):
 * 0x0A2000, or one in the zones of this firmware, where the original firmware or an earlier
 * layout may have left data. By physical address, for the serial port only. PROTECTED for any
 * other sector, and for one that holds settings of this firmware, or a slot or config in use:
 * the computer looks after the apps. Both check the result, and can be repeated. */
typedef enum {
    PY25Q16_SPARE_OK,
    PY25Q16_SPARE_PROTECTED,
    PY25Q16_SPARE_FAILED
} PY25Q16_Spare_t;
PY25Q16_Spare_t PY25Q16_EraseSpare(uint32_t Address);
PY25Q16_Spare_t PY25Q16_WriteSpare(uint32_t Address, const void *pBuffer, uint32_t Size);

/* What is in a physical 4 KB sector, without giving its content: number of bytes
 * that are not erased (0xFF), plus PY25Q16_SURVEY_OURS for the sectors this
 * firmware chose for its settings. Only reads. */
#define PY25Q16_SURVEY_OURS     0x8000u
#define PY25Q16_SURVEY_ERROR    0xFFFFu
uint32_t PY25Q16_GetSectorCount(void);
uint16_t PY25Q16_SurveySector(uint32_t Sector);

/* The pages of the overlay apps, their journal and the APRS log (flash_layout.h), by physical
 * address. They go around the cache of the settings. Outside of these zones, or in a page that
 * holds settings, PoolIsOurs() is false, nothing is written and reads give 0xFF.
 * PoolWrite() erases a sector only when a bit has to be set again. */
bool PY25Q16_PoolIsOurs(uint32_t Address);
bool PY25Q16_PoolRead(uint32_t Address, void *pBuffer, uint32_t Size);
bool PY25Q16_PoolWrite(uint32_t Address, const void *pBuffer, uint32_t Size);
bool PY25Q16_PoolErase(uint32_t Address);

#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
/* Config of the settings: 0 for config M, wherever the directory has put its sectors, or
 * LAYOUT_CONFIG_BASE(n). Only the addresses below 0x00B000 follow it: calibration and boot
 * logo are shared. Forget the cache first, it belongs to the previous config. */
void PY25Q16_SetBankBase(uint32_t Base);
void PY25Q16_InvalidateCache(void);

/* Physical address of the nth sector of a config, 0 being config M */
#define PY25Q16_BANK_SECTORS    11u
uint32_t PY25Q16_BankSector(uint8_t Bank, uint32_t Index);

/* The zones of multiboot and multiconfig, by physical address: slots, configs, state.
 * Anything else is refused, and so is a sector there that holds the calibration, the
 * boot logo or the directory. ZoneErase() takes whole sectors. ZoneWrite() takes any
 * range and only clears bits. Both check the result; all return true when it is right. */
bool PY25Q16_ZoneIsBlank(uint32_t Address, uint32_t Size);
/* None of the sectors of config M, of the calibration or of the logo had to go there. */
bool PY25Q16_ZoneIsFree(uint32_t Address, uint32_t Size);
bool PY25Q16_ZoneErase(uint32_t Address, uint32_t Size);
bool PY25Q16_ZoneWrite(uint32_t Address, const void *pBuffer, uint32_t Size);
#endif

/* False when no free room was found: settings then only live in RAM. */
bool PY25Q16_IsPersistent(void);

#endif
