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
 * Finds out how much RAM the AP8048 really has. The vendor's SDK describes 128 KB
 * in three blocks, for a family of chips; the linker script only uses 32 KB.
 */

#ifndef DRIVER_RAMPROBE_H
#define DRIVER_RAMPROBE_H

#include <stdint.h>

#define RAMPROBE_FIRST      0x20000000u
#define RAMPROBE_END        0x20020000u
#define RAMPROBE_BLOCK      0x400u

typedef enum {
    RAMPROBE_WORKS   = 0,   // every word keeps what is written to it
    RAMPROBE_IN_USE  = 1,   // stack and variables of this program: not tested
    RAMPROBE_ABSENT  = 2,   // bus fault
    RAMPROBE_NO_HOLD = 3,   // answers, but does not keep what is written
    RAMPROBE_MIRROR  = 4,   // same memory as a lower address
} RAMPROBE_Result_t;

/* Tests one block, and puts back every word right after its test. Checksum: of its
 * content, to find out whether something else changes it between two calls. */
RAMPROBE_Result_t RAMPROBE_TestBlock(uint32_t Address, uint16_t *pChecksum);

/* End of the RAM this program uses, as an offset from RAMPROBE_FIRST */
uint32_t RAMPROBE_GetUsed(void);

#endif
