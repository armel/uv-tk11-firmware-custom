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
#include "driver/backlight.h"
#include "driver/crc.h"
#include "driver/mb_flash.h"
#include "driver/py25q16.h"
#include "misc.h"
#include "ui/multiboot.h"

#define SECTOR_SIZE     LAYOUT_SECTOR_SIZE
#define PAGE_SIZE       0x100u
#define PAGE_WORDS      (PAGE_SIZE / 4u)

// ---------------------------------------------------------------------------
// Encryption of the programs of radios with a 5.x bootloader
// ---------------------------------------------------------------------------

/* Same method as tk11/tools/code_key.py, which has the explanations. Of an address, bits 2
 * to 6 give a rule; the rule names more address bits, which choose one mode of eight. */
typedef struct {
    uint32_t key[4];
    uint32_t rule[32];      // eight modes, 4 bits each; 15: not known
    uint16_t bits[32];      // bit n: bit 7 + n of the address counts
    uint8_t  mode[15];
} mb_cipher_t;

/* Key number, then what is reversed or inverted */
#define KEY_BYTES       (1u << 2)
#define KEY_BITS        (1u << 3)
#define ADDRESS_BYTES   (1u << 4)
#define WORD_BYTES      (1u << 5)
#define MODE_UNKNOWN    15u

/* Written by tk11/archive/tests/test_multiboot.py --table */
static const mb_cipher_t CIPHER = {
    .key  = { 0x7696CB25u, 0xE4A1AE04u, 0x61C5FC30u, 0x57ED7866u },
    .rule = {
        0x00000000u, 0x00000001u, 0x00000002u, 0x00000002u,
        0x00000003u, 0x00000003u, 0x00000004u, 0x00000015u,
        0x00000006u, 0x00000007u, 0x00000007u, 0x00000000u,
        0x00000003u, 0x00000005u, 0x00000007u, 0x00000000u,
        0x00002304u, 0x00000013u, 0x00004C39u, 0x0000405Du,
        0x000000C4u, 0x000000ABu, 0x00000008u, 0x00000000u,
        0x0000FE9Au, 0xF06DF2B0u, 0xFB10F732u, 0x79238C04u,
        0xD5040123u, 0x4C5E391Au, 0xAB109732u, 0x00007923u,
    },
    .bits = {
        0x000u, 0x000u, 0x000u, 0x000u, 0x000u, 0x000u, 0x000u, 0x800u,
        0x000u, 0x000u, 0x000u, 0x000u, 0x000u, 0x000u, 0x000u, 0x000u,
        0x024u, 0x004u, 0x005u, 0x005u, 0x001u, 0x001u, 0x000u, 0x000u,
        0xC00u, 0xE00u, 0xE00u, 0x680u, 0x2C0u, 0x0E0u, 0x0E0u, 0x060u,
    },
    .mode = { 0x34, 0x39, 0x1E, 0x21, 0x18, 0x3B, 0x37, 0x04, 0x35, 0x1A, 0x32, 0x2E, 0x20, 0x2A, 0x30 },
};

// ---------------------------------------------------------------------------
// Copier
// ---------------------------------------------------------------------------

/* From the moment it erases the program, the copier must not depend on it: neither code nor
 * constants. It is compiled apart, in the section mb_ramfunc, and copied to the memory of the
 * overlay apps, which no app uses at that time. It works at any address, so nothing has to
 * be linked there: cmake/check_mb_ramfunc.cmake checks that it refers to nothing outside.
 * All it needs is in this structure, next to it. */
typedef struct {
    SPI_FLASH_INFO info __attribute__((aligned(4)));    // of the flash, for the ROM
    uint8_t        unprotect[4];        // see FlashUnlock() in py25q16.c
    uint32_t       source;              // of the image in the flash
    uint32_t       size;                // of the image
    uint8_t       *line;                // gauge on the screen, or NULL
    bool           encrypted;           // this radio runs encrypted programs
    uint32_t       page[PAGE_WORDS];    // what a page has to be
    uint32_t       check[PAGE_WORDS];   // what it is
    mb_cipher_t    cipher;
} mb_job_t;

/* The flash functions of driver.a only call these ones, in the ROM of the chip, with the
 * clock of the flash not gated in between. 0: done. */
#define ROM_READ        ((int32_t (*)(const SPI_FLASH_INFO *, uint32_t, void *, uint32_t))0x007C0411u)
#define ROM_WRITE       ((int32_t (*)(const SPI_FLASH_INFO *, uint32_t, const void *, uint32_t))0x007C0415u)
#define ROM_ERASE       ((int32_t (*)(const SPI_FLASH_INFO *, uint32_t, uint32_t))0x007C0419u)
#define ROM_IOCTL       ((int32_t (*)(const SPI_FLASH_INFO *, uint32_t, const void *, uint32_t))0x007C0421u)
#define CLOCK_GATES     (*(volatile uint32_t *)0x4001F010u)
#define CLOCK_GATE_FLASH (1u << 5)

/* Those of SpiMasterSendByte() */
#define SPIM_RECEIVED   (*(volatile uint32_t *)0x40011000u)
#define SPIM_SEND       (*(volatile uint32_t *)0x40011004u)
#define SPIM_DONE       (*(volatile uint32_t *)0x4222041Cu)
#define SPIM_TIMEOUT    100000u
#define LCD_CS          AP8048_GPIO_BIT(GPIO_B_OUT, 3)
#define LCD_A0          AP8048_GPIO_BIT(GPIO_B_OUT, 2)
#define LCD_WIDTH       128u

/* Without this word in the program, the bootloader starts nothing and waits for the cable. */
#define MARK            0xB0BEBDC9u
#define MARK_OFFSET     0x9Cu

/* The gauge, as in ui/multiboot.c */
#define GAUGE_FIRST     5u
#define GAUGE_COLUMNS   118u
#define GAUGE_FILLED    0x2Du

#define ATTEMPTS        3u

/* noinline: GCC must not copy them back into functions that are in the flash. */
#define MB_RAM          __attribute__((section("mb_ramfunc"), noinline, noclone, used))

extern uint8_t  __start_mb_ramfunc[], __stop_mb_ramfunc[];
extern uint8_t  _app_overlay[];         // 4 KB, Core/ap8048.ld
extern uint32_t _eflash_used;           // end of this program

#define APP_OVERLAY_SIZE 0x1000u

/* Encrypts a page. False when the encryption of an address is not known. */
MB_RAM static bool mb_ram_encrypt(const mb_cipher_t *cipher, uint32_t address, uint32_t *word)
{
    for (uint32_t i = 0; i < PAGE_WORDS; i++, address += 4u)
    {
        const uint32_t rule  = (address >> 2) & 31u;
        uint32_t       index = 0;

        for (uint32_t bits = cipher->bits[rule], from = address >> 7; bits; bits >>= 1, from >>= 1)
            if (bits & 1u)
                index = (index << 1) | (from & 1u);

        const uint32_t number = (cipher->rule[rule] >> (index * 4u)) & 15u;

        if (number == MODE_UNKNOWN)
            return false;

        const uint32_t mode  = cipher->mode[number];
        uint32_t       value = cipher->key[mode & 3u];

        if (mode & KEY_BYTES)
            value = __REV(value);
        if (mode & KEY_BITS)
            value = ~value;
        value  ^= (mode & ADDRESS_BYTES) ? __REV(address) : address;
        word[i] = ((mode & WORD_BYTES) ? __REV(word[i]) : word[i]) ^ value;
    }

    return true;
}

MB_RAM static bool mb_ram_send(uint32_t value)
{
    SPIM_SEND = value;
    for (uint32_t i = 0; !SPIM_DONE; i++)
        if (i == SPIM_TIMEOUT)
            return false;
    (void)SPIM_RECEIVED;
    return true;
}

/* One row of the screen, blank without a line. False when the screen does not follow: it
 * must neither stop nor delay the copy. */
MB_RAM static bool mb_ram_draw(uint32_t row, const uint8_t *line)
{
    LCD_CS = 0;
    LCD_A0 = 0;
    bool ok = mb_ram_send(0xB0u | row) && mb_ram_send(0x10u) && mb_ram_send(0x04u);
    LCD_A0 = 1;
    for (uint32_t i = 0; i < LCD_WIDTH && ok; i++)
        ok = mb_ram_send(line ? line[i] : 0u);
    LCD_CS = 1;
    return ok;
}

/* Of a sector of the program, as it is in the flash; 0 if it cannot be read */
MB_RAM static uint32_t mb_ram_sum(mb_job_t *job, uint32_t offset)
{
    uint32_t sum = 1;

    for (uint32_t end = offset + SECTOR_SIZE; offset < end; offset += PAGE_SIZE)
    {
        if (ROM_READ(&job->info, MB_INT_APP_BASE + offset, job->check, PAGE_SIZE) != 0)
            return 0;
        for (uint32_t i = 0; i < PAGE_WORDS; i++)
            sum = ((sum << 5) | (sum >> 27)) ^ job->check[i];
    }

    return sum ? sum : 1u;
}

/* Not a sector that is blank already: most of the room after a program is, and an erase
 * takes a moment. */
MB_RAM static bool mb_ram_erase(mb_job_t *job, uint32_t offset)
{
    for (uint32_t attempt = 0; ; attempt++)
    {
        bool blank = true;

        for (uint32_t page = 0; page < SECTOR_SIZE && blank; page += PAGE_SIZE)
        {
            if (ROM_READ(&job->info, MB_INT_APP_BASE + offset + page, job->check, PAGE_SIZE) != 0)
                blank = false;
            for (uint32_t i = 0; i < PAGE_WORDS; i++)
                if (job->check[i] != 0xFFFFFFFFu)
                    blank = false;
        }

        if (blank)
            return true;
        if (attempt == ATTEMPTS)
            return false;

        // The bootloader has lifted the protection of the flash: only a precaution
        if (attempt)
            ROM_IOCTL(&job->info, IOCTL_FLASH_UNPROTECT, job->unprotect, 3u);
        ROM_ERASE(&job->info, MB_INT_APP_BASE + offset, SECTOR_SIZE);
    }
}

/* Writes job->page, and reads it back. */
MB_RAM static bool mb_ram_write(mb_job_t *job, uint32_t offset)
{
    for (uint32_t attempt = 0; attempt < ATTEMPTS; attempt++)
    {
        ROM_WRITE(&job->info, MB_INT_APP_BASE + offset, job->page, PAGE_SIZE);

        bool same = ROM_READ(&job->info, MB_INT_APP_BASE + offset, job->check, PAGE_SIZE) == 0;
        for (uint32_t i = 0; i < PAGE_WORDS; i++)
            if (job->check[i] != job->page[i])
                same = false;
        if (same)
            return true;
    }

    return false;
}

/* Copies a page of the program, whose sector is erased. */
MB_RAM static bool mb_ram_copy(mb_job_t *job, uint32_t offset)
{
    if (offset >= job->size)
        return true;            // stays erased, as after an update over the cable

    if (ROM_READ(&job->info, job->source + offset, job->page, PAGE_SIZE) != 0)
        return false;
    for (uint32_t i = job->size - offset; i < PAGE_SIZE; i++)
        ((uint8_t *)job->page)[i] = 0xFFu;
    if (job->encrypted && !mb_ram_encrypt(&job->cipher, MB_INT_APP_BASE + offset, job->page))
        return false;

    if (offset == 0)
    {
        // The mark on its own, once the rest of its page is right
        const uint32_t mark = job->page[MARK_OFFSET / 4u];

        job->page[MARK_OFFSET / 4u] = 0xFFFFFFFFu;
        if (!mb_ram_write(job, offset))
            return false;
        job->page[MARK_OFFSET / 4u] = mark;
    }

    return mb_ram_write(job, offset);
}

/* Replaces the program, then restarts the radio. Only returns if the flash refused the first
 * change, with nothing changed. */
MB_RAM static void mb_ram_reflash(mb_job_t *job)
{
    const uint32_t interrupts = NVIC->ISER[0];
    const uint32_t tick       = SysTick->CTRL;

    /* The handlers are about to disappear. Masked, and each of them off as well: it is not
     * known whether the ROM lifts the mask. */
    __disable_irq();
    NVIC->ICER[0] = 0xFFFFFFFFu;
    SysTick->CTRL = 0;
    SCB->ICSR     = SCB_ICSR_PENDSTCLR_Msk;
    CLOCK_GATES  &= ~CLOCK_GATE_FLASH;

    const uint32_t before = mb_ram_sum(job, 0);

    if (before == 0)
        goto unchanged;

    for (uint32_t attempt = 0; attempt < ATTEMPTS; attempt++)
    {
        /* First the sector with the mark: from now on, the bootloader starts nothing */
        if (!mb_ram_erase(job, 0))
        {
            if (attempt == 0 && mb_ram_sum(job, 0) == before)
                goto unchanged;
            continue;
        }

        bool ok = true;

        for (uint32_t sector = SECTOR_SIZE; sector < MB_INT_APP_SIZE && ok; sector += SECTOR_SIZE)
        {
            ok = mb_ram_erase(job, sector);
            for (uint32_t page = 0; page < SECTOR_SIZE && ok; page += PAGE_SIZE)
                ok = mb_ram_copy(job, sector + page);

            if (job->line)
            {
                for (uint32_t i = 0; i < sector * GAUGE_COLUMNS / (MB_INT_APP_SIZE - SECTOR_SIZE); i++)
                    ((volatile uint8_t *)job->line)[GAUGE_FIRST + i] = GAUGE_FILLED;
                if (!mb_ram_draw(7u, job->line))
                    job->line = NULL;
            }
        }

        /* The page with the mark last, once all the others are right */
        for (uint32_t page = SECTOR_SIZE; page && ok; )
        {
            page -= PAGE_SIZE;
            ok = mb_ram_copy(job, page);
        }

        if (ok)
            break;
    }

    /* The screen keeps its image until the program sets it up again: blank meanwhile */
    for (uint32_t row = 0; row < 8u && job->line; row++)
        if (!mb_ram_draw(row, NULL))
            break;

    for (;;)
    {
        __DSB();
        SCB->AIRCR = (0x5FAu << SCB_AIRCR_VECTKEY_Pos) | SCB_AIRCR_SYSRESETREQ_Msk;
        __DSB();
    }

unchanged:
    CLOCK_GATES  |= CLOCK_GATE_FLASH;
    SysTick->CTRL = tick;
    NVIC->ISER[0] = interrupts;
    __enable_irq();
}

/* A function of the copier, where mb_load_copier() puts it. The compiler must not know which
 * one it is: it would branch straight to the one in the flash. */
#define IN_RAM(function) ({                                                                     \
    uint32_t address_ = (uint32_t)(function) - (uint32_t)__start_mb_ramfunc + (uint32_t)_app_overlay; \
    __asm volatile("" : "+r"(address_));                                                        \
    (__typeof__(&(function)))address_; })

/* Puts the copier in the memory of the overlay apps, and its data after it. NULL when the
 * memory does not hold what was written to it. */
static mb_job_t *mb_load_copier(void)
{
    const uint32_t size = (uint32_t)(__stop_mb_ramfunc - __start_mb_ramfunc);
    mb_job_t      *job  = (mb_job_t *)(_app_overlay + ((size + 3u) & ~3u));

    if (((size + 3u) & ~3u) + sizeof(*job) > APP_OVERLAY_SIZE)
        return NULL;

    memcpy(_app_overlay, __start_mb_ramfunc, size);
    memset(job, 0, sizeof(*job));
    memcpy(&job->cipher, &CIPHER, sizeof(CIPHER));
    __DSB();
    __ISB();

    return memcmp(_app_overlay, __start_mb_ramfunc, size) == 0 &&
           memcmp(&job->cipher, &CIPHER, sizeof(CIPHER)) == 0 ? job : NULL;
}

/* How this radio stores its program, found from the running one: read by the processor, it is
 * always plain; read by the ROM, it is as in the flash. Checks every page the copier will
 * write, with the function it will use: what this accepts, the copier writes properly. */
static bool mb_find_form(mb_job_t *job)
{
    for (uint32_t offset = 0; offset < MB_INT_APP_SIZE; offset += PAGE_SIZE)
    {
        const uint32_t address = MB_INT_APP_BASE + offset;

        memcpy(job->page, (const void *)address, PAGE_SIZE);
        if (!PY25Q16_ReadPhysical(address, job->check, PAGE_SIZE))
            return false;

        if (offset == 0)
            job->encrypted = memcmp(job->page, job->check, PAGE_SIZE) != 0;
        if (job->encrypted && !IN_RAM(mb_ram_encrypt)(&job->cipher, address, job->page))
            return false;
        if (memcmp(job->page, job->check, PAGE_SIZE) != 0)
            return false;
    }

    return true;
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

_Static_assert(sizeof(mb_slot_header_t) == 64u, "the slot header is the same as on the UV-K1");
_Static_assert(sizeof(mb_state_t) == 28u, "the record is made of 28 bytes");
_Static_assert(LAYOUT_MB_STATE_SIZE == 2u * SECTOR_SIZE, "two sectors, written in turn");

#define ZONE_SLOT(n)        (1u << (n))
#define ZONE_CONFIG(n)      (1u << (8u + (n)))

/* A record takes less than this; the rest of its sector always stays blank. */
#define STATE_ROOM          64u

/* Zones that are ours, from the last record that was read or written */
static uint16_t gZones;

static uint32_t mb_state_base(uint32_t copy)
{
    return LAYOUT_MB_STATE_BASE + copy * SECTOR_SIZE;
}

static mb_mark_status_t mb_read_copy(uint32_t copy, mb_state_t *st)
{
    if (!PY25Q16_ReadPhysical(mb_state_base(copy), st, sizeof(*st)))
        return MB_MARK_IO;
    if (st->magic == 0xFFFFFFFFu)
        return MB_MARK_MISSING;
    if (st->magic != MB_STATE_MAGIC ||
        st->state_crc32 != CRC_Calculate32(0, st, offsetof(mb_state_t, state_crc32)) ||
        (uint8_t)~st->slot_inv != st->firmware_slot || st->firmware_slot >= MB_SLOT_COUNT ||
        (uint8_t)~st->bank_inv != st->config_bank   || st->config_bank   >= MB_BANK_COUNT ||
        st->image_size == 0 || st->image_size > MB_INT_APP_SIZE)
        return MB_MARK_CORRUPT;

    return MB_MARK_VALID;
}

/* copy (may be NULL) tells where the newest record is; 1 when there is none, for the first
 * one to go to copy 0. */
static mb_mark_status_t mb_read_state(mb_state_t *state, mb_state_t *previous, uint32_t *copy)
{
    mb_state_t             st[2];
    const mb_mark_status_t status[2] = { mb_read_copy(0, &st[0]), mb_read_copy(1, &st[1]) };
    uint32_t               newest    = 1;

    if (previous)
        memset(previous, 0, sizeof(*previous));

    // A record that cannot be read may be the newest: choose nothing
    if (!PY25Q16_IsPersistent() || status[0] == MB_MARK_IO || status[1] == MB_MARK_IO)
        return MB_MARK_IO;

    if (status[0] == MB_MARK_VALID &&
        (status[1] != MB_MARK_VALID || (int32_t)(st[0].generation - st[1].generation) > 0))
        newest = 0;
    if (copy)
        *copy = newest;

    if (status[newest] != MB_MARK_VALID)
        return status[0] == MB_MARK_MISSING && status[1] == MB_MARK_MISSING ? MB_MARK_MISSING : MB_MARK_CORRUPT;

    *state = st[newest];
    if (previous && status[newest ^ 1u] == MB_MARK_VALID)
        *previous = st[newest ^ 1u];
    gZones = state->zones;

    return MB_MARK_VALID;
}

mb_mark_status_t MB_ReadActiveState(mb_state_t *state, mb_state_t *previous)
{
    return mb_read_state(state, previous, NULL);
}

uint8_t MB_SetActiveState(const mb_state_t *state)
{
    mb_state_t             st, check;
    uint32_t               copy;
    const mb_mark_status_t status = mb_read_state(&st, NULL, &copy);

    if (status == MB_MARK_IO)
        return MB_ERR_SPI;

    /* Without any valid record, these sectors may hold something that is not ours: more than
     * the first record, cut while it was written. */
    if (status != MB_MARK_VALID)
    {
        memset(&st, 0, sizeof(st));
        for (uint32_t i = 0; i < 2u; i++)
            if (!PY25Q16_ZoneIsBlank(mb_state_base(i) + STATE_ROOM, SECTOR_SIZE - STATE_ROOM))
                return MB_ERR_PROTECTED;
    }

    const uint32_t generation = st.generation + 1u;
    const uint16_t zones      = st.zones | state->zones;

    st             = *state;
    st.magic       = MB_STATE_MAGIC;
    st.generation  = generation;
    st.zones       = zones;
    st.slot_inv    = (uint8_t)~st.firmware_slot;
    st.bank_inv    = (uint8_t)~st.config_bank;
    st.state_crc32 = CRC_Calculate32(0, &st, offsetof(mb_state_t, state_crc32));

    copy ^= 1u;
    if (!PY25Q16_ZoneErase(mb_state_base(copy), SECTOR_SIZE) ||
        !PY25Q16_ZoneWrite(mb_state_base(copy), &st, sizeof(st)))
        return MB_ERR_SPI;
    if (mb_read_copy(copy, &check) != MB_MARK_VALID || memcmp(&check, &st, sizeof(st)) != 0)
        return MB_ERR_CRC;

    gZones = zones;
    return MB_OK;
}

bool MB_OwnsAddress(uint32_t address)
{
    if (address >= LAYOUT_MB_STATE_BASE && address < LAYOUT_MB_STATE_BASE + LAYOUT_MB_STATE_SIZE)
        return gZones != 0;
    if (address >= LAYOUT_SLOTS_BASE && address < LAYOUT_SLOTS_BASE + LAYOUT_SLOTS_SIZE)
        return gZones & ZONE_SLOT((address - LAYOUT_SLOTS_BASE) / LAYOUT_SLOT_SIZE);
    if (address >= LAYOUT_CONFIGS_BASE && address < LAYOUT_CONFIGS_BASE + LAYOUT_CONFIGS_SIZE)
        return gZones & ZONE_CONFIG((address - LAYOUT_CONFIGS_BASE) / LAYOUT_CONFIG_SIZE);
    return false;
}

/* In a config: the version of the firmware that used it last, "v8.0.0" */
#define VERSION_ADDRESS     0x00A160u

/* To be called before anything is written to a zone: records that it is ours, if it is blank.
 * Without the state, lost for some reason, recognizes a slot by its header and a config
 * by the version that Fusion writes in it. Config M has this version too: a zone where it
 * is, because its own place was not free, is refused. */
static uint8_t mb_claim(uint16_t zone, uint32_t base, uint32_t size)
{
    mb_state_t             st;
    const mb_mark_status_t status = mb_read_state(&st, NULL, NULL);
    uint8_t                mark[4];

    if (status != MB_MARK_VALID)
        return status == MB_MARK_IO ? MB_ERR_SPI : MB_ERR_PROTECTED;
    if (!PY25Q16_ZoneIsFree(base, size))
        return MB_ERR_PROTECTED;
    if (st.zones & zone)
        return MB_OK;

    if (!PY25Q16_ZoneIsBlank(base, size))
    {
        static const uint32_t magic = MB_SLOT_MAGIC;
        const bool            slot  = size == LAYOUT_SLOT_SIZE;

        if (!PY25Q16_ReadPhysical(slot ? base : base + VERSION_ADDRESS, mark, sizeof(mark)))
            return MB_ERR_SPI;
        if (slot ? memcmp(mark, &magic, sizeof(mark)) != 0
                 : mark[0] != 'v' || mark[1] < '0' || mark[1] > '9' || mark[2] != '.')
            return MB_ERR_PROTECTED;
    }

    st.zones |= zone;
    return MB_SetActiveState(&st);
}

static uint8_t mb_claim_slot(uint8_t slot)
{
    return mb_claim(ZONE_SLOT(slot), LAYOUT_SLOT_BASE(slot), LAYOUT_SLOT_SIZE);
}

/* Config M always is */
static uint8_t mb_claim_bank(uint8_t bank)
{
    return bank ? mb_claim(ZONE_CONFIG(bank), LAYOUT_CONFIG_BASE(bank), LAYOUT_CONFIG_SIZE) : MB_OK;
}

// ---------------------------------------------------------------------------
// Slots
// ---------------------------------------------------------------------------

uint8_t MB_SlotInfo(uint8_t slot, mb_slot_header_t *out_header)
{
    mb_slot_header_t  local;
    mb_slot_header_t *hdr = out_header ? out_header : &local;

    if (slot >= MB_SLOT_COUNT)
        return MB_ERR_SLOT;
    if (!PY25Q16_ReadPhysical(LAYOUT_SLOT_BASE(slot), hdr, sizeof(*hdr)))
        return MB_ERR_SPI;
    if (hdr->magic != MB_SLOT_MAGIC)
        return MB_ERR_MAGIC;
    if (hdr->hdr_version > MB_HDR_VERSION)
        return MB_ERR_VERSION;
    if (!(hdr->flags & MB_FLAG_COMMITTED))
        return MB_ERR_NOT_COMMITTED;
    if (hdr->image_size <= PAGE_SIZE || hdr->image_size > MB_INT_APP_SIZE)
        return MB_ERR_SIZE;
    return MB_OK;
}

/* What cmake/check_image.py checks: a program of the UV-K1 has the same slot header. */
static bool mb_is_program(const uint32_t *start, uint32_t size)
{
    return start[0] > 0x20000000u && start[0] <= 0x20020000u && start[0] % 8u == 0 &&
           (start[1] & 1u) && start[1] >= MB_INT_APP_BASE + PAGE_SIZE && start[1] < MB_INT_APP_BASE + size &&
           start[MARK_OFFSET / 4u] == MARK;
}

uint8_t MB_ValidateSlot(uint8_t slot, mb_slot_header_t *out_header, uint32_t *out_crc)
{
    mb_slot_header_t  local;
    mb_slot_header_t *hdr = out_header ? out_header : &local;
    uint32_t          page[PAGE_WORDS];
    uint32_t          crc     = 0;
    bool              program = false;
    const uint8_t     err     = MB_SlotInfo(slot, hdr);

    if (err != MB_OK)
        return err;

    for (uint32_t offset = 0; offset < hdr->image_size; offset += PAGE_SIZE)
    {
        const uint32_t left = hdr->image_size - offset;

        if (!PY25Q16_ReadPhysical(LAYOUT_SLOT_BASE(slot) + LAYOUT_SLOT_IMAGE_OFFSET + offset, page, PAGE_SIZE))
            return MB_ERR_SPI;
        if (offset == 0)
            program = mb_is_program(page, hdr->image_size);
        crc = CRC_Calculate32(crc, page, left < PAGE_SIZE ? left : PAGE_SIZE);
    }

    if (out_crc)
        *out_crc = crc;
    if (crc != hdr->image_crc32)
        return MB_ERR_CRC;
    return program ? MB_OK : MB_ERR_MISMATCH;
}

uint8_t MB_SlotErase(uint8_t slot)
{
    if (slot >= MB_SLOT_COUNT || slot == MB_SLOT_BACKUP || slot == MB_GetRunningSlot())
        return MB_ERR_SLOT;

    const uint8_t err = mb_claim_slot(slot);
    if (err != MB_OK)
        return err;

    if (PY25Q16_ZoneIsBlank(LAYOUT_SLOT_BASE(slot), LAYOUT_SLOT_SIZE))
        return MB_OK;

    /* Full brightness meanwhile, or the screen blinks at each sector: nothing dims the light
     * while the flash is erased. A light that is off stays off. */
    const uint8_t light = BACKLIGHT_GetBrightness();
    if (light)
    {
        BACKLIGHT_SetBrightness(10);
        BACKLIGHT_UpdateTickless();
    }
    const bool erased = PY25Q16_ZoneErase(LAYOUT_SLOT_BASE(slot), LAYOUT_SLOT_SIZE);
    BACKLIGHT_SetBrightness(light);

    return erased ? MB_OK : MB_ERR_SPI;
}

uint8_t MB_SlotWrite(uint8_t slot, uint32_t offset, const uint8_t *data, uint32_t len)
{
    if (slot >= MB_SLOT_COUNT || slot == MB_SLOT_BACKUP || slot == MB_GetRunningSlot())
        return MB_ERR_SLOT;
    if (offset > LAYOUT_SLOT_SIZE || len > LAYOUT_SLOT_SIZE - offset)
        return MB_ERR_SIZE;
    if (!(gZones & ZONE_SLOT(slot)))
        return MB_ERR_PROTECTED;

    return PY25Q16_ZoneWrite(LAYOUT_SLOT_BASE(slot) + offset, data, len) ? MB_OK : MB_ERR_SPI;
}

uint8_t MB_RestoreSlot(uint8_t slot, uint8_t *progress_line)
{
    static const uint8_t unprotect[3] = { 0x35, 0xBA, 0x69 };
    mb_slot_header_t     hdr;
    mb_state_t           before, after;
    mb_job_t            *job;
    uint8_t              err = MB_ValidateSlot(slot, &hdr, NULL);

    if (err == MB_OK)
        err = mb_claim_bank(slot);
    if (err != MB_OK)
        return err;
    if (mb_read_state(&before, NULL, NULL) != MB_MARK_VALID)
        return MB_ERR_PROTECTED;

    after               = before;
    after.image_size    = hdr.image_size;
    after.image_crc32   = hdr.image_crc32;
    after.firmware_slot = slot;
    after.config_bank   = slot;
    after.flags         = 0;

    if (MB_InternalMatchesState(&after))
    {
        // The very program that runs: nothing to copy
        err = MB_SetActiveState(&after);
        if (err != MB_OK)
            return err;
        NVIC_SystemReset();
    }

    job = mb_load_copier();
    if (job == NULL)
        return MB_ERR_RAM_LOAD;
    if (SpiFlashGetInfo(&job->info) != 0 || !mb_find_form(job))
        return MB_ERR_MISMATCH;
    memcpy(job->unprotect, unprotect, sizeof(unprotect));
    job->source = LAYOUT_SLOT_BASE(slot) + LAYOUT_SLOT_IMAGE_OFFSET;
    job->size   = hdr.image_size;
    job->line   = progress_line;

    // Before the copy: the program that starts next only knows what the state says
    after.flags = MB_STATE_STARTING;
    err = MB_SetActiveState(&after);
    if (err == MB_OK)
    {
        IN_RAM(mb_ram_reflash)(job);
        err = MB_ERR_SPI;
    }

    (void)MB_SetActiveState(&before);
    return err;
}

// ---------------------------------------------------------------------------
// Configs
// ---------------------------------------------------------------------------

uint32_t MB_BankBase(uint8_t bank)
{
    // Config M is wherever the directory of py25q16.c says
    return bank > 0 && bank < MB_BANK_COUNT ? LAYOUT_CONFIG_BASE(bank) : 0;
}

uint8_t MB_SetActiveBank(uint8_t bank)
{
    mb_state_t st;

    if (bank >= MB_BANK_COUNT)
        return MB_ERR_SLOT;

    const uint8_t err = mb_claim_bank(bank);
    if (err != MB_OK)
        return err;
    if (mb_read_state(&st, NULL, NULL) != MB_MARK_VALID)
        return MB_ERR_PROTECTED;

    st.config_bank = bank;
    return MB_SetActiveState(&st);
}

/* The last sector of a config, with the settings, holds the version that tells whether it was
 * ever used, see SETTINGS_IsBlank(). Its sector is erased first, and the version is written
 * last: a config is whole, or blank. The version may also be in the log of this sector, that
 * only counts with its header: this one is written just before. */
#define SECTOR_SETTINGS     (PY25Q16_BANK_SECTORS - 1u)
#define VERSION_OFFSET      (VERSION_ADDRESS % SECTOR_SIZE)
#define VERSION_SIZE        16u

uint8_t MB_BankErase(uint8_t bank)
{
    if (bank == 0 || bank >= MB_BANK_COUNT)
        return MB_ERR_SLOT;

    const uint8_t err = mb_claim_bank(bank);
    if (err != MB_OK)
        return err;

    for (uint32_t i = PY25Q16_BANK_SECTORS; i-- > 0;)
        if (!PY25Q16_ZoneErase(PY25Q16_BankSector(bank, i), SECTOR_SIZE))
            return MB_ERR_SPI;

    return MB_OK;
}

#ifdef ENABLE_FEAT_F4HWN_CPY_CFG
uint8_t MB_BankCopy(uint8_t src, uint8_t dst, mb_progress_fn progress)
{
    uint32_t page[PAGE_WORDS];
    uint8_t  version[VERSION_SIZE];
    uint8_t  header[PY25Q16_LOG_HEADER];

    if (src >= MB_BANK_COUNT || dst >= MB_BANK_COUNT || src == dst)
        return MB_ERR_SLOT;

    const uint8_t err = mb_claim_bank(dst);
    if (err != MB_OK)
        return err;
    if (!PY25Q16_ZoneErase(PY25Q16_BankSector(dst, SECTOR_SETTINGS), SECTOR_SIZE))
        return MB_ERR_SPI;

    for (uint32_t i = 0; i < PY25Q16_BANK_SECTORS; i++)
    {
        const uint32_t from = PY25Q16_BankSector(src, i);
        const uint32_t to   = PY25Q16_BankSector(dst, i);

        if (progress)
            progress(i, PY25Q16_BANK_SECTORS);
        if (!PY25Q16_ZoneErase(to, SECTOR_SIZE))
            return MB_ERR_SPI;
        for (uint32_t offset = 0; offset < SECTOR_SIZE; offset += PAGE_SIZE)
        {
            if (!PY25Q16_ReadPhysical(from + offset, page, PAGE_SIZE))
                return MB_ERR_SPI;
            if (i == SECTOR_SETTINGS && offset == VERSION_OFFSET / PAGE_SIZE * PAGE_SIZE)
            {
                memcpy(version, (uint8_t *)page + VERSION_OFFSET % PAGE_SIZE, VERSION_SIZE);
                memset((uint8_t *)page + VERSION_OFFSET % PAGE_SIZE, 0xFF, VERSION_SIZE);
            }
            if (i == SECTOR_SETTINGS && offset == PY25Q16_LOG_OFFSET)
            {
                memcpy(header, page, sizeof(header));
                memset(page, 0xFF, sizeof(header));
            }
            if (!PY25Q16_ZoneWrite(to + offset, page, PAGE_SIZE))
                return MB_ERR_SPI;
        }
    }

    const uint32_t settings = PY25Q16_BankSector(dst, SECTOR_SETTINGS);

    if (!PY25Q16_ZoneWrite(settings + PY25Q16_LOG_OFFSET, header, sizeof(header)) ||
        !PY25Q16_ZoneWrite(settings + VERSION_OFFSET, version, VERSION_SIZE))
        return MB_ERR_SPI;
    if (progress)
        progress(PY25Q16_BANK_SECTORS, PY25Q16_BANK_SECTORS);
    return MB_OK;
}
#endif

// ---------------------------------------------------------------------------
// Running program
// ---------------------------------------------------------------------------

#define PROGRAM     ((const uint8_t *)MB_INT_APP_BASE)

bool MB_InternalMatchesState(const mb_state_t *state)
{
    return state->image_size != 0 && state->image_size <= MB_INT_APP_SIZE &&
           CRC_Calculate32(0, PROGRAM, state->image_size) == state->image_crc32;
}

void MB_GetInternalState(mb_state_t *state)
{
    memset(state, 0, sizeof(*state));
    state->image_size  = (uint32_t)&_eflash_used - MB_INT_APP_BASE;
    state->image_crc32 = CRC_Calculate32(0, PROGRAM, state->image_size);
}

bool MB_GetSlotState(uint8_t slot, mb_state_t *state)
{
    mb_slot_header_t hdr;

    memset(state, 0, sizeof(*state));
    if (MB_SlotInfo(slot, &hdr) != MB_OK)
        return false;

    state->image_size    = hdr.image_size;
    state->image_crc32   = hdr.image_crc32;
    state->firmware_slot = slot;
    state->config_bank   = slot;
    return MB_InternalMatchesState(state);
}

uint8_t MB_BackupToSlotM(mb_progress_fn progress)
{
    const uint32_t   base = LAYOUT_SLOT_BASE(MB_SLOT_BACKUP);
    mb_state_t       st;
    mb_slot_header_t hdr;
    uint8_t          err  = mb_claim_slot(MB_SLOT_BACKUP);

    if (err != MB_OK)
        return err;

    MB_GetInternalState(&st);
    if (progress)
        progress(0, st.image_size);

    // The header first: until it is back, the slot is empty
    if (!PY25Q16_ZoneErase(base, LAYOUT_SLOT_IMAGE_OFFSET))
        return MB_ERR_SPI;

    for (uint32_t done = 0; done < MB_INT_APP_SIZE; done += SECTOR_SIZE)
    {
        const uint32_t image = base + LAYOUT_SLOT_IMAGE_OFFSET + done;

        if (!PY25Q16_ZoneErase(image, SECTOR_SIZE))
            return MB_ERR_SPI;
        if (done >= st.image_size)
            continue;

        const uint32_t left = st.image_size - done;
        const uint32_t size = left < SECTOR_SIZE ? left : SECTOR_SIZE;

        if (!PY25Q16_ZoneWrite(image, PROGRAM + done, size))
            return MB_ERR_SPI;
        if (progress)
            progress(done + size, st.image_size);
    }

    memset(&hdr, 0, sizeof(hdr));
    hdr.magic       = MB_SLOT_MAGIC;
    hdr.hdr_version = MB_HDR_VERSION;
    hdr.flags       = MB_FLAG_COMMITTED;
    hdr.image_size  = st.image_size;
    hdr.image_crc32 = st.image_crc32;
    strncpy(hdr.name, EDITION_STRING, MB_NAME_LEN - 1);
    strncpy(hdr.fw_version, VERSION_STRING_2, MB_VERSION_LEN - 1);

    if (!PY25Q16_ZoneWrite(base, &hdr, sizeof(hdr)))
        return MB_ERR_SPI;
    return MB_ValidateSlot(MB_SLOT_BACKUP, NULL, NULL);
}
