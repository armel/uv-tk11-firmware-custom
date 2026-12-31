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
 * Factory calibration of the original firmware. Layout, and how sure it is:
 * tk11/docs/tk11-factory-data.md
 */

#ifndef DRIVER_FACTORY_H
#define DRIVER_FACTORY_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t OpenRssi;
    uint8_t CloseRssi;
    uint8_t OpenNoise;
    uint8_t CloseNoise;
    uint8_t OpenGlitch;
    uint8_t CloseGlitch;
} FACTORY_Squelch_t;

void FACTORY_Init(void);

/* Squelch thresholds at a frequency (10 Hz units) for levels 1 to 9. False when
 * the factory data is missing or does not look as expected. */
bool FACTORY_GetSquelch(uint32_t Frequency, uint8_t Level, FACTORY_Squelch_t *pSquelch);

#ifdef ENABLE_VOX
bool FACTORY_GetVox(uint8_t level, uint16_t *open, uint16_t *close);
#endif

#ifndef ENABLE_RX_ONLY
/* Setting of the power amplifier for a level of the menu, from 0 (LOW 1) to 6
 * (HIGH). LOW 5, MID and HIGH are the low, medium and high power of the original
 * firmware. False, and nothing written, when transmitting is out of the question at
 * this frequency (10 Hz units): outside 136 to 174 and 400 to 470 MHz, or without a
 * sound calibration. */
#define FACTORY_LEVEL_LOW5  4u
#define FACTORY_LEVEL_MID   5u
#define FACTORY_LEVEL_HIGH  6u

bool FACTORY_GetTxPower(uint32_t Frequency, uint8_t Level, uint8_t *pBias, uint8_t *pGain);

/* The most that the original firmware uses at this frequency, 0 when it is False above */
uint8_t FACTORY_GetTxBiasMax(uint32_t Frequency);

/* Only the first of the two reasons, to tell them apart on the screen */
bool FACTORY_IsTxBand(uint32_t Frequency);
#endif

#endif
