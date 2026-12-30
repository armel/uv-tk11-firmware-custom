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

#ifdef ENABLE_FEAT_F4HWN_MEMORY_MAP

#include <stdbool.h>

#include "driver/ap8048.h"
#include "driver/crc.h"
#include "driver/ramprobe.h"

/* A smaller RAM may answer several times over the address range: an address then
 * reaches the same cell with one of these bits cleared. */
#define MIRROR_FIRST_BIT    0x01000u
#define MIRROR_LAST_BIT     0x10000u

// Core/Src/ramprobe.S
bool RAMPROBE_CanRead(uint32_t Address);
bool RAMPROBE_Exchange(uint32_t Address, uint32_t Other, uint32_t Pattern, uint32_t Seen[3]);

extern uint8_t _end;            // Core/ap8048.ld

static RAMPROBE_Result_t TestWord(uint32_t Address)
{
    uint32_t seen[3];

    for (uint32_t bit = MIRROR_FIRST_BIT; bit <= MIRROR_LAST_BIT; bit <<= 1)
    {
        // Without a lower address to compare with, only test the word itself
        const bool     compare = (Address & bit) && RAMPROBE_CanRead(Address & ~bit);
        const uint32_t other   = compare ? Address & ~bit : Address;

        if (!compare && bit != MIRROR_FIRST_BIT)
            continue;

        for (uint32_t i = 0; i < 2; i++)
        {
            const uint32_t pattern = i ? ~(Address ^ 0x5AA5C33Cu) : Address ^ 0x5AA5C33Cu;

            if (!RAMPROBE_Exchange(Address, other, pattern, seen) || seen[2] != pattern)
                return RAMPROBE_NO_HOLD;
            if (compare && seen[0] != pattern && seen[1] == pattern)
                return RAMPROBE_MIRROR;
        }
    }

    return RAMPROBE_WORKS;
}

static RAMPROBE_Result_t TestBlock(uint32_t Address, uint16_t *pChecksum)
{
    const uint32_t end = Address + RAMPROBE_BLOCK;

    // Read everything first: nothing is written to a block with a hole in it
    for (uint32_t a = Address; a < end; a += 4)
        if (!RAMPROBE_CanRead(a))
            return RAMPROBE_ABSENT;

    *pChecksum = CRC_Calculate((const void *)Address, RAMPROBE_BLOCK);

    for (uint32_t a = Address; a < end; a += 4)
    {
        const RAMPROBE_Result_t result = TestWord(a);

        if (result != RAMPROBE_WORKS)
            return result;
    }

    return RAMPROBE_WORKS;
}

uint32_t RAMPROBE_GetUsed(void)
{
    return (uint32_t)&_end - RAMPROBE_FIRST;
}

RAMPROBE_Result_t RAMPROBE_TestBlock(uint32_t Address, uint16_t *pChecksum)
{
    const uint32_t    actlr = SCnSCB->ACTLR;
    RAMPROBE_Result_t result;

    *pChecksum = 0;

    if (Address - RAMPROBE_FIRST < RAMPROBE_GetUsed())
        return RAMPROBE_IN_USE;

    // Unbuffered writes: a refused one is then reported on the instruction itself
    SCnSCB->ACTLR = actlr | SCnSCB_ACTLR_DISDEFWBUF_Msk;
    __DSB();

    result = TestBlock(Address, pChecksum);

    SCnSCB->ACTLR = actlr;
    __DSB();

    return result;
}

#endif
