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

#include "driver/ap8048.h"
#include "driver/system.h"
#include "driver/systick.h"

#define UART_BAUD_RATE 38400u

void SystemInit(void)
{
    WdgDis();

    /* 96 MHz DPLL / 2: the flash controller cannot feed the core faster. */
    if (ClkModuleDivGet() == 1u)
    {
        ClkModuleDivSet(2u);
        loops_per_tick /= 2u;
    }

    ClkModuleGateEn(GPIO_CLK_GATE_EN);
    SYSTICK_Init();
    CacheInit();
}

void SYSTEM_ConfigureClocks(void)
{
    uint32_t primask;
    uint32_t rc;

    ClkModuleEn(BUART_CLK_EN);

    if (ClkModuleClkSelGet() == 0u)
        return;     /* already on the RC oscillator: the UART divider is unknown, leave it */

    /* The RC oscillator is some percent away from 48 MHz, not the same on every
     * radio: 3.5 % on a TK11(8), enough to lose most of the serial commands. The
     * chip keeps its real frequency, to 1 %, as measured in factory. */
    rc = RC48MHzTrimBy1MHz();
    if (rc == 0u)
        rc = SystemCoreClock;

    /* BuartInit() derives its divider from 96 MHz while the DPLL runs: ask for
     * the rate that gives the divider of the RC clock, before the switch. Once on
     * the RC clock BuartInit() would first calibrate it against the 32 kHz
     * crystal, which never returns on this board, so it must not be called. */
    BuartInit(UART_BAUD_RATE * 96000u / (rc / 1000u), 8u, 0u, 1u);

    primask = __get_PRIMASK();
    __disable_irq();
    ClkSwitchDpllToRc();
    ClkModuleDivSet(1u);
    ClkDpllClose();
    __set_PRIMASK(primask);

    if (ClkModuleClkSelGet() != 0u)
        BuartInit(UART_BAUD_RATE, 8u, 0u, 1u);  /* switch refused: still on the DPLL */
}

void SYSTEM_DelayMs(uint32_t Delay)
{
    SYSTICK_DelayUs(Delay * 1000);
}
