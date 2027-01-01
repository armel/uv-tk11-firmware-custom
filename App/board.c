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


#include <string.h>

#include "board.h"
#include "driver/ap8048.h"
#include "driver/backlight.h"
#include "driver/bk1080.h"
#include "driver/crc.h"
#ifdef ENABLE_FEAT_F4HWN_FACTORY_SQUELCH
    #include "driver/factory.h"
#endif
#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "driver/py25q16.h"
#include "driver/st7565.h"
#include "driver/system.h"
#include "ui/helper.h"

/* Drives an output of port C low, out of any reset state. */
static void BOARD_InitOutputC(uint32_t Bit)
{
    AP8048_GPIO_BIT(GPIO_C_IE, Bit)    = 0;
    AP8048_GPIO_BIT(GPIO_C_OUT, Bit)   = 0;
    AP8048_GPIO_BIT(GPIO_C_OUTDS, Bit) = 0;
    AP8048_GPIO_BIT(GPIO_C_OE, Bit)    = 1;
}

void BOARD_GPIO_Init(void)
{
    /* The torch is on the SWCLK pin: give it back to the GPIO block. */
    GpioSwIoConfig(GPIO_RESTORE_TO_GENERAL_IO);

    BOARD_InitOutputC(11);      /* speaker amplifier */
    /* Joins the sound of the processor to the microphone. Low as in the original
     * firmware, which only raises it with its sound output on: left alone, it
     * ties the microphone to an output that is off. */
    BOARD_InitOutputC(12);
    BOARD_InitOutputC(13);      /* green LED */
    BOARD_InitOutputC(14);      /* torch */

    /* A24 is the UART input: plain input until UART_Init(). Its pull-up is on when
     * both bits are 0, as after a reset, and stays on with the UART: the original
     * firmware and the bootloader both leave it that way. */
    GpioBuartRxIoConfig(GPIO_RESTORE_TO_GENERAL_IO);
    AP8048_GPIO_BIT(GPIO_A_OE, 24) = 0;
    AP8048_GPIO_BIT(GPIO_A_PU, 24) = 0;
    AP8048_GPIO_BIT(GPIO_A_PD, 24) = 0;
    AP8048_GPIO_BIT(GPIO_A_IE, 24) = 1;

    KEYBOARD_Init();
}

void BOARD_ADC_Init(void)
{
    SarAdcLdoinVolInit();
    SarAdcGpioSel(ADC_CHANNEL_B25);
}

/* The battery (two cells) reaches B25 through a 6:1 divider. */
#define BATTERY_DIVIDER         6u
/* Measured correction of the ADC reference, in thousandths. */
#define BATTERY_TRIM            1008u

void BOARD_ADC_GetBatteryInfo(uint16_t *pVoltage, uint16_t *pCurrent)
{
    const uint32_t mv = (uint32_t)SarAdcGetGpioVoltage(ADC_CHANNEL_B25) *
                        BATTERY_DIVIDER * BATTERY_TRIM / 1000u;

    /* The application expects the raw reading of the UV-K1, where 7.60 V gives
     * the calibration value (nominal 2000, menu BatCal). */
    *pVoltage = mv * 2000u / 7600u;
    *pCurrent = 0;
}

/* No free room in the flash memory: the radio works, but forgets its settings
 * and channels. Say so before the welcome screen. */
static void BOARD_ShowStorageWarning(void)
{
    UI_DisplayClear();
    UI_PrintStringSmallBold("NO FLASH SPACE", 0, 127, 2);
    UI_PrintStringSmallNormal("Settings will", 0, 127, 4);
    UI_PrintStringSmallNormal("not be saved", 0, 127, 5);
    ST7565_BlitFullScreen();
    GPIO_TurnOnBacklight();
    SYSTEM_DelayMs(3000);
    GPIO_TurnOffBacklight();
    UI_DisplayClear();
    ST7565_BlitFullScreen();
}

void BOARD_Init(void)
{
    BOARD_GPIO_Init();
    /* Blank and initialise the LCD as soon as its GPIOs are available. */
    ST7565_Init();
    BACKLIGHT_InitHardware();

    /* Leaves the DPLL, whose harmonics fall into the receive bands, for the RC
     * oscillator. After the LCD: this is the order known to work. */
    SYSTEM_ConfigureClocks();

    BOARD_ADC_Init();
    PY25Q16_Init();
#ifdef ENABLE_FEAT_F4HWN_FACTORY_SQUELCH
    FACTORY_Init();
#endif
#ifdef ENABLE_FMRADIO
    BK1080_Init0();
#endif
#ifdef ENABLE_UART
    CRC_Init();
#endif

    if (!PY25Q16_IsPersistent())
        BOARD_ShowStorageWarning();
}
