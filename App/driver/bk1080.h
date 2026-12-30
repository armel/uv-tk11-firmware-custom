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
 * Broadcast FM receiver. The TK11 carries an RDA5807M; the BK1080 names are kept
 * so that the application code (app/fm.c, audio.c, ...) stays as it is on the
 * UV-K1. Frequencies are in 100 kHz units.
 */

#ifndef DRIVER_BK1080_H
#define DRIVER_BK1080_H

#include <stdbool.h>
#include <stdint.h>

void     BK1080_Init0(void);                                /* power off */
void     BK1080_Init(uint16_t Frequency, uint8_t band);     /* 0 = power off */
void     BK1080_Mute(bool Mute);
void     BK1080_SetFrequency(uint16_t frequency, uint8_t band);
uint16_t BK1080_GetFreqLoLimit(uint8_t band);
uint16_t BK1080_GetFreqHiLimit(uint8_t band);

/* True once the chip is locked on a frequency that carries a station. */
bool     BK1080_IsStation(void);

#endif
