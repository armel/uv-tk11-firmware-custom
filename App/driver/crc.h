/* Copyright 2023 Dual Tachyon
 * https://github.com/DualTachyon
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

#ifndef DRIVER_CRC_H
#define DRIVER_CRC_H

#include <stdint.h>

void CRC_Init(void);
uint16_t CRC_Calculate(const void *pBuffer, uint16_t Size);

/* CRC-32 of zlib, over several blocks: start with 0, then give the previous result. */
uint32_t CRC_Calculate32(uint32_t Crc, const void *pBuffer, uint32_t Size);

#endif

