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

#ifndef DRIVER_GPIO_H
#define DRIVER_GPIO_H

#include <stdint.h>
#include <stdbool.h>

#include "driver/ap8048.h"

/* An output "pin" is the bit-band address of its bit in the OUT register: set,
 * reset and toggle are then single atomic accesses, safe against interrupts. */
#define GPIO_MAKE_OUT_PIN(Port, Bit) AP8048_GPIO_BIT_ADDR(GPIO_##Port##_OUT, Bit)

#define GPIO_PIN_BACKLIGHT      GPIO_MAKE_OUT_PIN(A, 12)
#define GPIO_PIN_AUDIO_PATH     GPIO_MAKE_OUT_PIN(C, 11)
#define GPIO_PIN_LED_RX         GPIO_MAKE_OUT_PIN(C, 13)
#define GPIO_PIN_FLASHLIGHT     GPIO_MAKE_OUT_PIN(C, 14)

static inline void GPIO_SetOutputPin(uint32_t Pin)
{
    *(volatile uint32_t *)Pin = 1u;
}

static inline void GPIO_ResetOutputPin(uint32_t Pin)
{
    *(volatile uint32_t *)Pin = 0u;
}

static inline bool GPIO_IsOutputPinSet(uint32_t Pin)
{
    return *(volatile uint32_t *)Pin != 0u;
}

static inline void GPIO_TogglePin(uint32_t Pin)
{
    *(volatile uint32_t *)Pin = GPIO_IsOutputPinSet(Pin) ? 0u : 1u;
}

/* Speaker amplifier, shared by the BK4829 and the RDA5807M. */
static inline void GPIO_EnableAudioPath()
{
    GPIO_SetOutputPin(GPIO_PIN_AUDIO_PATH);
}

static inline void GPIO_DisableAudioPath()
{
    GPIO_ResetOutputPin(GPIO_PIN_AUDIO_PATH);
}

static inline void GPIO_TurnOnBacklight()
{
    GPIO_SetOutputPin(GPIO_PIN_BACKLIGHT);
}

static inline void GPIO_TurnOffBacklight()
{
    GPIO_ResetOutputPin(GPIO_PIN_BACKLIGHT);
}

/* PTT1 and PTT2 share one ADC input (B24), see driver/keyboard.c. */
bool GPIO_IsPttPressed(void);

#endif
