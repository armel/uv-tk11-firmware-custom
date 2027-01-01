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

#ifndef DRIVER_SYSTEM_H
#define DRIVER_SYSTEM_H

#include <stdint.h>

/* First C code after reset, called by Core/startup_ap8048.s before Main(). */
void SystemInit(void);

/* Moves the core from the DPLL to the internal 48 MHz RC oscillator, whose
 * harmonics do not fall into the receive bands, and sets the UART up. */
void SYSTEM_ConfigureClocks(void);

/* Measures the RC oscillator again, which moves with the temperature, and sets the
 * SysTick on it. About 3 ms, interrupts on. */
void SYSTEM_UpdateClock(void);

void SYSTEM_DelayMs(uint32_t Delay);

#endif
