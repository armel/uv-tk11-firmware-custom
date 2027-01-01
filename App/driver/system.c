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

#include <stdbool.h>

#include "driver/ap8048.h"
#include "driver/system.h"
#include "driver/systick.h"

#define UART_BAUD_RATE 38400u

/* What the vendor library accepts for the RC oscillator, in Hz: 48 MHz +- 10 % */
#define RC_MIN 43200000u
#define RC_MAX 52800000u

/* One measure of the RC oscillator counts by steps of 16384 Hz, 0.03 %: the mean of
 * these is ten times finer, and takes about 3 ms. */
#define RC_MEASURES 32u

static bool rc_measured;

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

/* The RC oscillator in Hz, against the 32 kHz crystal; 0 if that gives nothing, after
 * one second without the crystal. Interrupts on: the time limit needs the SysTick. */
static uint32_t SYSTEM_MeasureRc(void)
{
    uint32_t sum = 0;

    for (uint32_t i = 0; i < RC_MEASURES; i++)
    {
        const uint32_t rc = ClkUseOsc32kCheckRc48m();

        if (rc < RC_MIN || rc > RC_MAX)
            return 0;
        sum += rc;
    }

    return sum / RC_MEASURES;
}

void SYSTEM_UpdateClock(void)
{
    uint32_t rc;

    if (!rc_measured)
        return;

    rc = SYSTEM_MeasureRc();
    if (rc != 0u)
        SYSTICK_SetClock(rc);
    else
        rc_measured = false;    /* do not wait for the crystal again */
}

void SYSTEM_ConfigureClocks(void)
{
    uint32_t primask;
    uint32_t rc;

    ClkModuleEn(BUART_CLK_EN);

    if (ClkModuleClkSelGet() == 0u)
        return;     /* already on the RC oscillator: the UART divider is unknown, leave it */

    /* The RC oscillator is some percent away from 48 MHz, not the same on every
     * radio: 3.5 % on a TK11(8), enough to lose most of the serial commands. Some
     * chips keep its real frequency, to 1 %, as measured in factory: a first value,
     * in case the measure below gives nothing. */
    rc = RC48MHzTrimBy1MHz();
    if (rc == 0u)
        rc = SystemCoreClock;

    /* BuartInit() derives its divider from 96 MHz while the DPLL runs: ask for
     * the rate that gives the divider of the RC clock, before the switch. */
    BuartInit(UART_BAUD_RATE * 96000u / (rc / 1000u), 8u, 0u, 1u);

    primask = __get_PRIMASK();
    __disable_irq();
    ClkSwitchDpllToRc();
    ClkModuleDivSet(1u);
    __set_PRIMASK(primask);

    /* Once on the RC clock, BuartInit() measures it against the 32 kHz crystal,
     * the reference of the DPLL, as in the original firmware. Measured here first, not
     * to wait again in BuartInit() for a crystal that does not run. The same value gives
     * true milliseconds, and the clock of the apps. */
    if (ClkModuleClkSelGet() == 0u)
    {
        const uint32_t measured = SYSTEM_MeasureRc();

        if (measured != 0u)
        {
            rc = measured;
            rc_measured = true;
            BuartInit(UART_BAUD_RATE, 8u, 0u, 1u);
        }
        SYSTICK_SetClock(rc);
    }
    else
        BuartInit(UART_BAUD_RATE, 8u, 0u, 1u);  /* switch refused: still on the DPLL */

    ClkDpllClose();
}

void SYSTEM_DelayMs(uint32_t Delay)
{
    SYSTICK_DelayUs(Delay * 1000);
}
