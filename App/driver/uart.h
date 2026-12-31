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


#ifndef DRIVER_UART_H
#define DRIVER_UART_H

#include <stdint.h>
#include <stdbool.h>

/* Receive ring, filled by the UART interrupt. The name comes from the UV-K1,
 * where a DMA channel fills it: app/uart.c reads it the same way here. */
extern uint8_t UART_DMA_Buffer[256];

void UART_Init(void);
void UART_Send(const void *pBuffer, uint32_t Size);
void UART_LogSend(const void *pBuffer, uint32_t Size);

/* Position of the next byte the interrupt will write. */
uint8_t UART_RxWriteIndex(void);

/* Empties the hardware FIFO (4 bytes) into the ring. Called by the UART
 * interrupt and, as a safety net, by the 1 ms tick: both run at the same
 * priority, so neither can interrupt the other. */
void UART_RxDrain(void);

/* Manual PTT can share a level with incoming serial data. */
void UART_PttTick10ms(void);
bool UART_PttBusy(void);

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    bool UART_IsCableConnected(void);
    void UART_K5ViewerDiscardInput(void);
#endif

#endif
