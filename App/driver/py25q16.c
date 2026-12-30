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


#include <stddef.h>
#include <string.h>

#include "driver/ap8048.h"
#include "driver/crc.h"
#include "driver/flash_layout.h"
#include "driver/py25q16.h"
#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
    #include "driver/mb_flash.h"
#endif
#include "misc.h"

/*
 * The flash also holds the bootloader, this program and the data of the original
 * firmware: see flash_layout.h. The header of the original image names two more
 * addresses, 0x100000 (constant data) and 0x1A0000 (user data), both blank on the
 * radio that was measured.
 *
 * Nothing in there may be destroyed. The first start therefore only takes sectors
 * that are entirely blank, see PickSector(), and records them in a directory
 * sector. Later starts look for that directory, and bring to its place in the layout
 * any listed sector that is elsewhere, see DirectoryMove(). A sector that is
 * not listed in a valid directory is never erased, except the two of
 * SPARE_SECTORS, on request from a computer that has a copy of them.
 */

#define SECTOR_SIZE         LAYOUT_SECTOR_SIZE
#define PAGE_SIZE           0x100u
#define FLASH_SIZE_MIN      LAYOUT_FLASH_SIZE

/* Where a directory, and the sectors it lists, can be found. Older builds took any
 * blank sector in there. */
#define ALLOC_FIRST         (LAYOUT_DIRECTORY_BASE / SECTOR_SIZE)
#define ALLOC_LAST          ((LAYOUT_OTHERS_BASE - 1u) / SECTOR_SIZE)

/* Limits of PY25Q16_ReadFactory() */
#define FACTORY_FIRST       0x090000u
#define FACTORY_END         (LAYOUT_STOCK_BASE + LAYOUT_STOCK_SIZE)

/* Isolated sectors that PY25Q16_EraseSpare() may free: 77 bytes of unknown use, and
 * the start-up logo of the original firmware. */
#define SPARE_SECTORS       { 0x0A2000u / SECTOR_SIZE, 0x156000u / SECTOR_SIZE }

/* Logical sectors: channels, names, attributes, VFOs, settings (0x0-0xA),
 * calibration (0x10), boot logo (0x11). */
#define SECTOR_CALIBRATION  0x10u
#define SECTOR_LOGO         0x11u
#define SECTOR_COUNT        13u
#define INDEX_CALIBRATION   11u

#define DIRECTORY_MAGIC     0x34465554u     // "TUF4"
#define DIRECTORY_VERSION   1u

/* The directory sector is a journal of up to 16 records, one per page: the last valid
 * one is the current one. To move sectors, a new record is first written without its
 * magic number. It is then pending, and claims the blank sectors it lists; the magic
 * number makes it valid once they are filled. None of this needs an erase: there is
 * always a valid record, whenever the power is cut. */
#define DIRECTORY_PENDING   0xFFFFFFFFu
#define RECORD_COUNT        (SECTOR_SIZE / PAGE_SIZE)

typedef struct __attribute__((packed)) {
    uint32_t Magic;
    uint16_t Version;
    uint16_t Count;
    uint16_t Sector[SECTOR_COUNT];
    uint16_t Crc;                           // of everything before it
} Directory_t;

typedef enum {
    RECORD_NONE,
    RECORD_PENDING,
    RECORD_VALID
} Record_t;

static uint16_t gSectorMap[SECTOR_COUNT];
static uint16_t gDirectorySector;
static uint8_t  gDirectoryPage;         // of the current record
static uint16_t gFlashSectors;          // 0 until the size is known
static bool     gPersistent;
static bool     gFirstUse;
static bool     gCalibrationBlank = true;
#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
static uint32_t gBankBase;              // of the config in use, 0 for config M
#endif

/* One logical sector, by index; without storage, the settings themselves. */
static uint8_t  gCache[SECTOR_SIZE] __attribute__((aligned(4)));
#define CACHE_EMPTY         0xFFu
static uint8_t  gCacheIndex = CACHE_EMPTY;

// ---------------------------------------------------------------------------
// Default calibration
// ---------------------------------------------------------------------------

/* The original firmware's calibration has another layout, and is left alone.
 * These values stand in until something writes the logical sector: squelch
 * thresholds (rssi 60->168, noise 64->17, glitch 100->10, for levels 0 to 9)
 * that only serve when driver/factory.c finds no factory ones, no transmit
 * power, nominal battery scale. */
typedef struct __attribute__((packed)) {
    uint8_t  Squelch[2][6][16];     // 0x000 UHF, 0x060 VHF
    uint16_t Rssi[2][4];            // 0x0C0 UHF, 0x0C8 VHF
    uint8_t  TxPower[7][16];        // 0x0D0
    uint16_t Battery[6];            // 0x140
    uint8_t  Reserved[0x3C];        // 0x14C
    int16_t  XtalOffset;            // 0x188
    uint16_t Unused[2];             // 0x18A
    uint8_t  VolumeGain;            // 0x18E
    uint8_t  DacGain;               // 0x18F
} Calibration_t;

_Static_assert(sizeof(Calibration_t) == 0x190, "calibration layout");

#define SQUELCH_DEFAULT {                                                       \
    {  60,  72,  84,  96, 108, 120, 132, 144, 156, 168 },   /* open RSSI    */  \
    {  56,  68,  80,  92, 104, 116, 128, 140, 152, 164 },   /* close RSSI   */  \
    {  64,  59,  54,  49,  44,  38,  33,  28,  23,  18 },   /* open noise   */  \
    {  68,  63,  58,  53,  48,  42,  37,  32,  27,  22 },   /* close noise  */  \
    { 104,  94,  84,  74,  64,  54,  44,  34,  24,  14 },   /* close glitch */  \
    { 100,  90,  80,  70,  60,  50,  40,  30,  20,  10 },   /* open glitch  */  \
}

static const Calibration_t DEFAULT_CALIBRATION = {
    .Squelch    = { SQUELCH_DEFAULT, SQUELCH_DEFAULT },
    .Rssi       = { { 110, 130, 150, 170 }, { 110, 130, 150, 170 } },
    .Battery    = { 1900, 2000, 1905, 2000, 2029, 2300 },
    .VolumeGain = 58,
    .DacGain    = 8,
};

// ---------------------------------------------------------------------------
// Physical access
// ---------------------------------------------------------------------------

static inline uint32_t PhysicalAddress(uint8_t Index)
{
#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
    if (gBankBase != 0 && Index < INDEX_CALIBRATION)
        return gBankBase + Index * SECTOR_SIZE;
#endif
    return (uint32_t)gSectorMap[Index] * SECTOR_SIZE;
}

static bool FlashUnlock(void)
{
    static const uint8_t key[3] = { 0x35, 0xBA, 0x69 };
    return SpiFlashIOCtl(IOCTL_FLASH_UNPROTECT, key, (uint32_t)sizeof(key)) == 0;
}

static bool IsBlank(const uint8_t *pData, uint32_t Size)
{
    while (Size--)
        if (*pData++ != 0xFF)
            return false;
    return true;
}

static bool FlashIsBlank(uint32_t Address, uint32_t Size)
{
    uint8_t buffer[64];

    for (; Size; Address += sizeof(buffer), Size -= sizeof(buffer))
        if (SpiFlashRead(Address, buffer, sizeof(buffer)) != 0 ||
            !IsBlank(buffer, sizeof(buffer)))
            return false;

    return true;
}

static bool FlashEraseSector(uint32_t Address)
{
    if (FlashIsBlank(Address, SECTOR_SIZE))
        return true;

    // The chip may be write protected: lift that on the first refusal
    if (SpiFlashErase(Address, SECTOR_SIZE) != 0 &&
        (!FlashUnlock() || SpiFlashErase(Address, SECTOR_SIZE) != 0))
        return false;

    return FlashIsBlank(Address, SECTOR_SIZE);
}

/* Address and data are page aligned, and the data is in RAM: the flash cannot
 * be read while it is being programmed. */
static bool FlashProgramPage(uint32_t Address, uint8_t *pPage)
{
    uint8_t buffer[64];

    if (IsBlank(pPage, PAGE_SIZE))
        return true;

    if (SpiFlashWrite(Address, pPage, PAGE_SIZE) != 0 &&
        (!FlashUnlock() || SpiFlashWrite(Address, pPage, PAGE_SIZE) != 0))
        return false;

    for (uint32_t i = 0; i < PAGE_SIZE; i += sizeof(buffer))
        if (SpiFlashRead(Address + i, buffer, sizeof(buffer)) != 0 ||
            memcmp(buffer, pPage + i, sizeof(buffer)) != 0)
            return false;

    return true;
}

#if defined(ENABLE_FEAT_F4HWN_FREE_SECTOR) || defined(ENABLE_FEAT_F4HWN_MULTIBOOT)
/* Within one page. Whole pages only: writes the rest of this one again, as it is. */
static bool FlashProgramPart(uint32_t Address, const void *pData, uint32_t Size)
{
    uint8_t        page[PAGE_SIZE] __attribute__((aligned(4)));
    const uint32_t offset = Address % PAGE_SIZE;

    if (SpiFlashRead(Address - offset, page, PAGE_SIZE) != 0)
        return false;
    memcpy(page + offset, pData, Size);

    return FlashProgramPage(Address - offset, page);
}
#endif

// ---------------------------------------------------------------------------
// Sector directory
// ---------------------------------------------------------------------------

static bool DirectoryIsValid(const Directory_t *pDirectory, uint32_t Sector)
{
    if (pDirectory->Magic   != DIRECTORY_MAGIC   ||
        pDirectory->Version != DIRECTORY_VERSION ||
        pDirectory->Count   != SECTOR_COUNT      ||
        pDirectory->Crc     != CRC_Calculate(pDirectory, offsetof(Directory_t, Crc)))
        return false;

    for (uint32_t i = 0; i < SECTOR_COUNT; i++)
    {
        const uint32_t sector = pDirectory->Sector[i];

        if (sector < ALLOC_FIRST || sector > ALLOC_LAST || sector == Sector)
            return false;

        for (uint32_t j = 0; j < i; j++)
            if (pDirectory->Sector[j] == sector)
                return false;
    }

    return true;
}

static Record_t DirectoryRead(uint32_t Sector, uint32_t Page, Directory_t *pDirectory)
{
    if (SpiFlashRead(Sector * SECTOR_SIZE + Page * PAGE_SIZE,
                     (uint8_t *)pDirectory, sizeof(*pDirectory)) != 0)
        return RECORD_NONE;

    // Pending as long as one bit of the magic number is still to be cleared
    const bool pending = pDirectory->Magic != DIRECTORY_MAGIC;

    if ((pDirectory->Magic & DIRECTORY_MAGIC) != DIRECTORY_MAGIC)
        return RECORD_NONE;

    pDirectory->Magic = DIRECTORY_MAGIC;    // the checksum counts it
    if (!DirectoryIsValid(pDirectory, Sector))
        return RECORD_NONE;

    return pending ? RECORD_PENDING : RECORD_VALID;
}

static bool DirectoryFind(void)
{
    Directory_t directory;

    for (uint32_t sector = ALLOC_FIRST; sector <= ALLOC_LAST; sector++)
    {
        for (uint32_t page = RECORD_COUNT; page-- > 0;)
        {
            if (DirectoryRead(sector, page, &directory) == RECORD_VALID)
            {
                memcpy(gSectorMap, directory.Sector, sizeof(gSectorMap));
                gDirectorySector = sector;
                gDirectoryPage   = page;
                return true;
            }
        }
    }

    return false;
}

/* Writes one field of a record, by programming its page again: only to clear bits. */
static bool DirectoryPatch(uint32_t Page, uint32_t Offset, const void *pField, uint32_t Size)
{
    const uint32_t address = gDirectorySector * SECTOR_SIZE + Page * PAGE_SIZE;

    if (SpiFlashRead(address, gCache, PAGE_SIZE) != 0)
        return false;

    memcpy(gCache + Offset, pField, Size);
    return FlashProgramPage(address, gCache);
}

/* A single bit: the record is either as before, or cancelled. */
static bool DirectoryCancel(uint32_t Page)
{
    static const uint16_t none = 0;
    return DirectoryPatch(Page, offsetof(Directory_t, Version), &none, sizeof(none));
}

/* Adds a record in the next blank page of the directory: its number, or RECORD_COUNT.
 * Magic: DIRECTORY_MAGIC, or DIRECTORY_PENDING. */
static uint32_t DirectoryAdd(const uint16_t *pMap, uint32_t Magic)
{
    Directory_t *pDirectory = (Directory_t *)gCache;

    for (uint32_t page = 0; page < RECORD_COUNT; page++)
    {
        const uint32_t address = gDirectorySector * SECTOR_SIZE + page * PAGE_SIZE;

        if (!FlashIsBlank(address, PAGE_SIZE))
            continue;

        memset(gCache, 0xFF, PAGE_SIZE);
        pDirectory->Magic   = DIRECTORY_MAGIC;
        pDirectory->Version = DIRECTORY_VERSION;
        pDirectory->Count   = SECTOR_COUNT;
        memcpy(pDirectory->Sector, pMap, sizeof(pDirectory->Sector));
        pDirectory->Crc     = CRC_Calculate(pDirectory, offsetof(Directory_t, Crc));
        pDirectory->Magic   = Magic;

        return FlashProgramPage(address, gCache) ? page : RECORD_COUNT;
    }

    return RECORD_COUNT;
}

/* Makes a map the current one. Its record is in this page. */
static void DirectoryUse(const uint16_t *pMap, uint32_t Page)
{
    memcpy(gSectorMap, pMap, sizeof(gSectorMap));
    gDirectoryPage = Page;
}

static bool IsListed(uint32_t Sector)
{
    for (uint32_t i = 0; i < SECTOR_COUNT; i++)
        if (Sector == gSectorMap[i])
            return true;

    return Sector == gDirectorySector;
}

/* The place of a sector in the layout, by index */
static uint32_t SectorPlace(uint32_t Index)
{
    return Index < INDEX_CALIBRATION
        ? LAYOUT_CONFIG_BASE(0u) + Index * SECTOR_SIZE
        : LAYOUT_CALIBRATION_BASE + (Index - INDEX_CALIBRATION) * SECTOR_SIZE;
}

/* The sector at Address, its place in the layout, if it is blank. Otherwise a page
 * of the app pool, the only zone that can do without some: the next blank one from
 * *pPage. Returns 0 when there is none left. */
static uint32_t PickSector(uint32_t Address, uint32_t *pPage)
{
    if (FlashIsBlank(Address, SECTOR_SIZE))
        return Address / SECTOR_SIZE;

    while (*pPage < (LAYOUT_APP_POOL_BASE + LAYOUT_APP_POOL_SIZE) / SECTOR_SIZE)
    {
        const uint32_t page = (*pPage)++;

        if (FlashIsBlank(page * SECTOR_SIZE, SECTOR_SIZE))
            return page;
    }

    return 0;
}

static bool DirectoryCreate(void)
{
    uint16_t map[SECTOR_COUNT];
    uint32_t page = LAYOUT_APP_POOL_BASE / SECTOR_SIZE;

    gDirectorySector = PickSector(LAYOUT_DIRECTORY_BASE, &page);
    if (gDirectorySector == 0)
        return false;

    for (uint32_t i = 0; i < SECTOR_COUNT; i++)
    {
        map[i] = PickSector(SectorPlace(i), &page);
        if (map[i] == 0)
            return false;
    }

    page = DirectoryAdd(map, DIRECTORY_MAGIC);
    if (page == RECORD_COUNT)
        return false;

    DirectoryUse(map, page);
    return true;
}

/* Every record but the current one is over: an older one, whose sectors were copied, or
 * a pending one, whose copy was cut short. Erases the sectors that only this record
 * lists, then cancels it. Nothing to do on a usual start. */
static bool DirectorySettle(void)
{
    Directory_t other;

    for (uint32_t page = 0; page < RECORD_COUNT; page++)
    {
        if (page == gDirectoryPage || DirectoryRead(gDirectorySector, page, &other) == RECORD_NONE)
            continue;

        for (uint32_t i = 0; i < SECTOR_COUNT; i++)
            if (!IsListed(other.Sector[i]) && !FlashEraseSector(other.Sector[i] * SECTOR_SIZE))
                return false;

        if (!DirectoryCancel(page))
            return false;
    }

    return true;
}

static bool SectorCopy(uint32_t From, uint32_t To)
{
    if (SpiFlashRead(From * SECTOR_SIZE, gCache, SECTOR_SIZE) != 0)
        return false;

    for (uint32_t page = 0; page < SECTOR_SIZE; page += PAGE_SIZE)
        if (!FlashProgramPage(To * SECTOR_SIZE + page, gCache + page))
            return false;

    return true;
}

/* Earlier builds put the settings elsewhere: brings them to their place in the layout.
 * Claim, copy, validate, and only then erase: a power cut at any moment loses nothing,
 * and the next start goes on from there. A sector whose place is not blank stays where
 * it is, and is tried again at each start. Several rounds, since a sector may leave
 * the place that another one needs. */
static void DirectoryMove(void)
{
    static const uint32_t magic = DIRECTORY_MAGIC;
    uint16_t              map[SECTOR_COUNT];

    while (DirectorySettle())
    {
        bool needed = false;

        memcpy(map, gSectorMap, sizeof(map));
        for (uint32_t i = 0; i < SECTOR_COUNT; i++)
        {
            const uint32_t place = SectorPlace(i);

            if (!IsListed(place / SECTOR_SIZE) && FlashIsBlank(place, SECTOR_SIZE))
            {
                map[i] = place / SECTOR_SIZE;
                needed = true;
            }
        }

        const uint32_t page = needed ? DirectoryAdd(map, DIRECTORY_PENDING) : RECORD_COUNT;

        if (page == RECORD_COUNT)
            return;

        for (uint32_t i = 0; i < SECTOR_COUNT; i++)
            if (map[i] != gSectorMap[i] && !SectorCopy(gSectorMap[i], map[i]))
                return;

        if (!DirectoryPatch(page, offsetof(Directory_t, Magic), &magic, sizeof(magic)))
        {
            // In doubt, the next start must not take this record for valid
            DirectoryCancel(page);
            return;
        }

        DirectoryUse(map, page);
    }
}

// ---------------------------------------------------------------------------
// Logical access
// ---------------------------------------------------------------------------

static uint8_t SectorIndex(uint32_t Address)
{
    const uint32_t sector = Address / SECTOR_SIZE;

    if (sector < INDEX_CALIBRATION)
        return sector;
    if (sector == SECTOR_CALIBRATION || sector == SECTOR_LOGO)
        return INDEX_CALIBRATION + sector - SECTOR_CALIBRATION;

    return SECTOR_COUNT;    // not stored: reads as erased
}

/* Without storage the cache holds the part of the map the radio cannot do
 * without: attributes, VFOs and settings. Channels are then not available. */
static uint8_t *RamByte(uint32_t Address)
{
    if (Address >= 0x8000u && Address < 0x8900u)
        return gCache + (Address - 0x8000u);
    if (Address >= 0x9000u && Address < 0x9100u)
        return gCache + 0x900u + (Address - 0x9000u);
    if (Address >= 0xA000u && Address < 0xA200u)
        return gCache + 0xA00u + (Address - 0xA000u);

    return NULL;
}

bool PY25Q16_IsPersistent(void)
{
    return gPersistent;
}

void PY25Q16_Init()
{
    SPI_FLASH_INFO info;

    memset(&info, 0, sizeof(info));
    SpiFlashInfoInit();

    gFirstUse   = true;
    gPersistent = false;

    if (SpiFlashGetInfo(&info) == 0 && info.Capacity >= FLASH_SIZE_MIN)
    {
        gFirstUse   = !DirectoryFind();
        gPersistent = !gFirstUse || DirectoryCreate();
        if (!gFirstUse)
            DirectoryMove();
    }

    gFlashSectors = info.Capacity / SECTOR_SIZE;

    if (gPersistent)
        gCalibrationBlank = FlashIsBlank(PhysicalAddress(INDEX_CALIBRATION), 0x200u);

    memset(gCache, 0xFF, sizeof(gCache));
}

bool PY25Q16_ReadFactory(uint32_t Address, void *pBuffer, uint32_t Size)
{
    return Address >= FACTORY_FIRST && Address < FACTORY_END &&
           Size <= FACTORY_END - Address &&
           SpiFlashRead(Address, pBuffer, Size) == 0;
}

#if defined(ENABLE_FEAT_F4HWN_FLASH_READ) || defined(ENABLE_FEAT_F4HWN_MULTIBOOT)
bool PY25Q16_ReadPhysical(uint32_t Address, void *pBuffer, uint32_t Size)
{
    const uint32_t end = gFlashSectors * SECTOR_SIZE;

    return Address < end && Size <= end - Address &&
           SpiFlashRead(Address, pBuffer, Size) == 0;
}
#endif

#if defined(ENABLE_FEAT_F4HWN_FREE_SECTOR) || defined(ENABLE_FEAT_F4HWN_MEMORY_MAP) || \
    defined(ENABLE_FEAT_F4HWN_OVERLAY_APPS)
/* One of the 14 sectors that hold the settings of this firmware, or a slot or config in use */
static bool IsOurs(uint32_t Sector)
{
#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
    if (MB_OwnsAddress(Sector * SECTOR_SIZE))
        return true;
#endif
    return gPersistent && IsListed(Sector);
}
#endif

#ifdef ENABLE_FEAT_F4HWN_FREE_SECTOR
static bool IsSpare(uint32_t Address, uint32_t Size)
{
    static const uint16_t spare[] = SPARE_SECTORS;
    const uint32_t        sector  = Address / SECTOR_SIZE;

    if (sector >= gFlashSectors || Size > SECTOR_SIZE - Address % SECTOR_SIZE || IsOurs(sector))
        return false;
    for (uint32_t i = 0; i < ARRAY_SIZE(spare); i++)
        if (sector == spare[i])
            return true;
    return false;
}

PY25Q16_Spare_t PY25Q16_EraseSpare(uint32_t Address)
{
    if (Address % SECTOR_SIZE != 0 || !IsSpare(Address, SECTOR_SIZE))
        return PY25Q16_SPARE_PROTECTED;

    return FlashEraseSector(Address) ? PY25Q16_SPARE_OK : PY25Q16_SPARE_FAILED;
}

PY25Q16_Spare_t PY25Q16_WriteSpare(uint32_t Address, const void *pBuffer, uint32_t Size)
{
    if (!IsSpare(Address, Size))
        return PY25Q16_SPARE_PROTECTED;
    if (Size > PAGE_SIZE - Address % PAGE_SIZE)
        return PY25Q16_SPARE_FAILED;

    return FlashProgramPart(Address, pBuffer, Size) ? PY25Q16_SPARE_OK : PY25Q16_SPARE_FAILED;
}
#endif

#ifdef ENABLE_FEAT_F4HWN_MEMORY_MAP
uint32_t PY25Q16_GetSectorCount(void)
{
    return gFlashSectors;
}

uint16_t PY25Q16_SurveySector(uint32_t Sector)
{
    uint8_t  buffer[64];
    uint16_t used = 0;

    for (uint32_t offset = 0; offset < SECTOR_SIZE; offset += sizeof(buffer))
    {
        if (SpiFlashRead(Sector * SECTOR_SIZE + offset, buffer, sizeof(buffer)) != 0)
            return PY25Q16_SURVEY_ERROR;

        for (uint32_t i = 0; i < sizeof(buffer); i++)
            used += buffer[i] != 0xFF;
    }

    return IsOurs(Sector) ? used | PY25Q16_SURVEY_OURS : used;
}
#endif

void PY25Q16_ReadBuffer(uint32_t Address, void *pBuffer, uint32_t Size)
{
    uint8_t *pOut = pBuffer;

    while (Size)
    {
        const uint8_t  index  = SectorIndex(Address);
        const uint32_t offset = Address % SECTOR_SIZE;
        uint32_t       length = SECTOR_SIZE - offset;

        if (length > Size)
            length = Size;

        if (index >= SECTOR_COUNT)
            memset(pOut, 0xFF, length);
        else if (index == INDEX_CALIBRATION && gCalibrationBlank)
        {
            const uint8_t *pDefault = (const uint8_t *)&DEFAULT_CALIBRATION;

            for (uint32_t i = 0; i < length; i++)
                pOut[i] = offset + i < sizeof(DEFAULT_CALIBRATION) ? pDefault[offset + i] : 0xFF;
        }
        else if (!gPersistent)
        {
            for (uint32_t i = 0; i < length; i++)
            {
                const uint8_t *pByte = RamByte(Address + i);
                pOut[i] = pByte ? *pByte : 0xFF;
            }
        }
        else if (SpiFlashRead(PhysicalAddress(index) + offset, pOut, length) != 0)
            memset(pOut, 0xFF, length);

        Address += length;
        pOut    += length;
        Size    -= length;
    }
}

/* Programs the pages of the cache that overlap [From, To). */
static bool CacheProgram(uint32_t From, uint32_t To)
{
    for (uint32_t page = From & ~(PAGE_SIZE - 1u); page < To; page += PAGE_SIZE)
        if (!FlashProgramPage(PhysicalAddress(gCacheIndex) + page, gCache + page))
            return false;

    return true;
}

/* pData may point into the flash or the RAM. Append: the caller will write the
 * rest of the sector next, so what follows is not worth programming. */
static void SectorWrite(uint8_t Index, uint32_t Offset, const uint8_t *pData, uint32_t Size, bool Append)
{
    bool     erase = false;
    uint32_t from  = Offset;
    uint32_t to    = Offset + Size;

    if (gCacheIndex != Index)
    {
        gCacheIndex = CACHE_EMPTY;
        if (SpiFlashRead(PhysicalAddress(Index), gCache, SECTOR_SIZE) != 0)
            return;
        gCacheIndex = Index;
    }

    if (Index == INDEX_CALIBRATION && gCalibrationBlank)
    {
        // First write: the default values become real, around the new ones
        memcpy(gCache, &DEFAULT_CALIBRATION, sizeof(DEFAULT_CALIBRATION));
        from = 0;
        to   = to > sizeof(DEFAULT_CALIBRATION) ? to : sizeof(DEFAULT_CALIBRATION);
        gCalibrationBlank = false;
        memcpy(gCache + Offset, pData, Size);
    }
    else
    {
        if (memcmp(gCache + Offset, pData, Size) == 0)
            return;

        // Programming only clears bits; setting one takes an erase
        for (uint32_t i = 0; i < Size && !erase; i++)
            erase = (gCache[Offset + i] & pData[i]) != pData[i];

        memcpy(gCache + Offset, pData, Size);
    }

    if (erase && Append)
        memset(gCache + to, 0xFF, SECTOR_SIZE - to);

    if (!erase && CacheProgram(from, to))
        return;

    // Needs an erase, or the quick way failed: one full rewrite, one retry
    for (unsigned int i = 0; i < 2; i++)
        if (FlashEraseSector(PhysicalAddress(Index)) && CacheProgram(0, SECTOR_SIZE))
            return;

    gCacheIndex = CACHE_EMPTY;  // unknown content: read it again next time
}

void PY25Q16_WriteBuffer(uint32_t Address, const void *pBuffer, uint32_t Size, bool Append)
{
    const uint8_t *pData = pBuffer;

    while (Size)
    {
        const uint8_t  index  = SectorIndex(Address);
        const uint32_t offset = Address % SECTOR_SIZE;
        uint32_t       length = SECTOR_SIZE - offset;

        if (length > Size)
            length = Size;

        if (!gPersistent)
        {
            for (uint32_t i = 0; i < length; i++)
            {
                uint8_t *pByte = RamByte(Address + i);
                if (pByte)
                    *pByte = pData[i];
            }
        }
        else if (index < SECTOR_COUNT)
            SectorWrite(index, offset, pData, length, Append);

        Address += length;
        pData   += length;
        Size    -= length;
    }
}

void PY25Q16_SectorErase(uint32_t Address)
{
    const uint8_t index = SectorIndex(Address);

    if (!gPersistent)
    {
        for (uint32_t i = 0; i < SECTOR_SIZE; i++)
        {
            uint8_t *pByte = RamByte((Address & ~(SECTOR_SIZE - 1u)) + i);
            if (pByte)
                *pByte = 0xFF;
        }
        return;
    }

    if (index >= SECTOR_COUNT)
        return;

    FlashEraseSector(PhysicalAddress(index));

    if (gCacheIndex == index)
        gCacheIndex = CACHE_EMPTY;
    if (index == INDEX_CALIBRATION)
        gCalibrationBlank = true;
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
// ---------------------------------------------------------------------------
// Overlay apps
// ---------------------------------------------------------------------------

bool PY25Q16_PoolIsOurs(uint32_t Address)
{
    return gPersistent && !IsListed(Address / SECTOR_SIZE) &&
           ((Address >= LAYOUT_APP_POOL_BASE && Address < LAYOUT_OTHERS_BASE) ||
            (Address >= LAYOUT_APRS_LOG_BASE && Address < LAYOUT_APRS_LOG_BASE + LAYOUT_APRS_LOG_SIZE));
}

bool PY25Q16_PoolRead(uint32_t Address, void *pBuffer, uint32_t Size)
{
    uint8_t  block[64] __attribute__((aligned(4)));
    uint8_t *pOut = pBuffer;
    bool     ok   = true;

    while (Size)
    {
        // An app may ask for any length, at any address of its memory
        const bool direct = ((uintptr_t)pOut & 3u) == 0 && Size >= sizeof(block);
        uint32_t   length = SECTOR_SIZE - Address % SECTOR_SIZE;

        if (length > Size)
            length = Size;
        if (!direct && length > sizeof(block))
            length = sizeof(block);

        if (!PY25Q16_PoolIsOurs(Address) ||
            SpiFlashRead(Address, direct ? pOut : block, length) != 0)
        {
            memset(pOut, 0xFF, length);
            ok = false;
        }
        else if (!direct)
            memcpy(pOut, block, length);

        Address += length;
        pOut    += length;
        Size    -= length;
    }

    return ok;
}

/* Within one sector. The page buffer keeps the settings cache out of it, unless the
 * sector has to be erased: the cache is then the only place that can hold it. */
static bool PoolProgram(uint32_t Address, const uint8_t *pData, uint32_t Size)
{
    uint8_t        page[PAGE_SIZE] __attribute__((aligned(4)));
    const uint32_t sector = Address - Address % SECTOR_SIZE;
    const uint32_t end    = Address + Size;
    bool           erase  = false;

    // First look at every page, so that nothing is written in vain
    for (uint32_t pass = 0; pass < 2 && !erase; pass++)
    {
        for (uint32_t base = Address - Address % PAGE_SIZE; base < end && !erase; base += PAGE_SIZE)
        {
            const uint32_t from = base > Address ? base : Address;
            const uint32_t to   = base + PAGE_SIZE < end ? base + PAGE_SIZE : end;

            if (SpiFlashRead(base, page, PAGE_SIZE) != 0)
                return false;

            for (uint32_t i = from; i < to; i++)
            {
                erase |= (page[i - base] & pData[i - Address]) != pData[i - Address];
                page[i - base] = pData[i - Address];
            }

            if (pass && !erase && !FlashProgramPage(base, page))
                erase = true;       // the quick way failed
        }
    }

    if (!erase)
        return true;

    gCacheIndex = CACHE_EMPTY;
    if (SpiFlashRead(sector, gCache, SECTOR_SIZE) != 0)
        return false;
    memcpy(gCache + (Address - sector), pData, Size);

    if (!FlashEraseSector(sector))
        return false;
    for (uint32_t offset = 0; offset < SECTOR_SIZE; offset += PAGE_SIZE)
        if (!FlashProgramPage(sector + offset, gCache + offset))
            return false;

    return true;
}

bool PY25Q16_PoolWrite(uint32_t Address, const void *pBuffer, uint32_t Size)
{
    const uint8_t *pData = pBuffer;

    while (Size)
    {
        uint32_t length = SECTOR_SIZE - Address % SECTOR_SIZE;

        if (length > Size)
            length = Size;
        if (!PY25Q16_PoolIsOurs(Address) || !PoolProgram(Address, pData, length))
            return false;

        Address += length;
        pData   += length;
        Size    -= length;
    }

    return true;
}

bool PY25Q16_PoolErase(uint32_t Address)
{
    return Address % SECTOR_SIZE == 0 && PY25Q16_PoolIsOurs(Address) && FlashEraseSector(Address);
}
#endif

#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
// ---------------------------------------------------------------------------
// Multiboot and multiconfig
// ---------------------------------------------------------------------------

_Static_assert(PY25Q16_BANK_SECTORS == INDEX_CALIBRATION &&
               PY25Q16_BANK_SECTORS * SECTOR_SIZE == LAYOUT_CONFIG_SIZE, "a config is what follows SetBankBase()");

void PY25Q16_SetBankBase(uint32_t Base)
{
    gBankBase = Base;
}

void PY25Q16_InvalidateCache(void)
{
    if (gPersistent)            // without storage, the cache is the settings
        gCacheIndex = CACHE_EMPTY;
}

uint32_t PY25Q16_BankSector(uint8_t Bank, uint32_t Index)
{
    return Bank ? LAYOUT_CONFIG_BASE(Bank) + Index * SECTOR_SIZE
                : (uint32_t)gSectorMap[Index] * SECTOR_SIZE;
}

/* The sector of this address may be written by multiboot. Config M is where the directory
 * says, usually in its zone. */
static bool ZoneIsOurs(uint32_t Address)
{
    const uint32_t sector = Address / SECTOR_SIZE;

    if (!gPersistent)
        return false;
    for (uint32_t i = 0; i < PY25Q16_BANK_SECTORS; i++)
        if (sector == gSectorMap[i])
            return true;

    return !IsListed(sector) &&
           ((Address >= LAYOUT_MB_STATE_BASE && Address < LAYOUT_MB_STATE_BASE + LAYOUT_MB_STATE_SIZE) ||
            (Address >= LAYOUT_SLOTS_BASE && Address < LAYOUT_CONFIGS_BASE + LAYOUT_CONFIGS_SIZE));
}

bool PY25Q16_ZoneIsBlank(uint32_t Address, uint32_t Size)
{
    return FlashIsBlank(Address, Size);
}

bool PY25Q16_ZoneErase(uint32_t Address, uint32_t Size)
{
    PY25Q16_InvalidateCache();

    for (; Size; Address += SECTOR_SIZE, Size -= SECTOR_SIZE)
        if (!ZoneIsOurs(Address) || !FlashEraseSector(Address))
            return false;

    return true;
}

bool PY25Q16_ZoneWrite(uint32_t Address, const void *pBuffer, uint32_t Size)
{
    const uint8_t *pData = pBuffer;

    PY25Q16_InvalidateCache();

    while (Size)
    {
        uint32_t length = PAGE_SIZE - Address % PAGE_SIZE;

        if (length > Size)
            length = Size;
        if (!ZoneIsOurs(Address) || !FlashProgramPart(Address, pData, length))
            return false;

        Address += length;
        pData   += length;
        Size    -= length;
    }

    return true;
}
#endif
