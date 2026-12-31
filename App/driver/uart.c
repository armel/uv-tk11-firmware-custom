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
#include <string.h>

#include "driver/ap8048.h"
#include "driver/uart.h"

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
#include "driver/keyboard.h"
#endif

static bool UART_IsLogEnabled;

uint8_t UART_DMA_Buffer[256];
static volatile uint8_t UART_RxIndex;   // wraps naturally at 256
static bool UART_IsReady;
static volatile uint8_t rxWindow, pttHold;
static volatile bool pttBurst;

void UART_PttTick10ms(void)
{
    // Same interrupt priority as UART_RxDrain.
    if (rxWindow)
        rxWindow--;
    if (pttHold)
        pttHold--;
}

bool UART_PttBusy(void)
{
    // An overlay may not poll the keys for longer than the quiet time.
    const bool burst = pttBurst;
    pttBurst = false;
    return burst || pttHold != 0;
}

void UART_Init(void)
{
    // A25 TX, A24 RX. The baud rate was set by SYSTEM_ConfigureClocks(), which
    // is the only moment BuartInit() may be called.
    GpioBuartTxIoConfig(1);

    // KEYBOARD_Init() is done with A24: give the pin to the UART
    GpioBuartRxIoConfig(1);
    BuartIOctl(UART_IOCTL_TXINT_SET, 0);
    BuartIOctl(UART_IOCTL_RXFIFO_CLR, 0);
    BuartIOctl(UART_IOCTL_DISENRX_SET, 1);

    UART_IsReady = true;
    NVIC_SetPriority(BUART_IRQn, 0);    // same level as the SysTick, see UART_RxDrain()
    BuartIOctl(UART_IOCTL_RXINT_SET, 1);
    NVIC_EnableIRQ(BUART_IRQn);
}

uint8_t UART_RxWriteIndex(void)
{
    return UART_RxIndex;
}

void UART_RxDrain(void)
{
    uint8_t data;

    if (!UART_IsReady)
        return;

    // A zero timeout returns at once when the FIFO is empty
    while (BuartRecv(&data, 1, 0) == 1)
    {
        // A key edge alone can look like a break. Look for a burst
        // containing data, even if the command parser rejects the frame.
        if (pttHold || (rxWindow && (data || UART_DMA_Buffer[(uint8_t)(UART_RxIndex - 1u)]))) {
            pttHold = 20;   // 200 ms
            pttBurst = true;
        }
        rxWindow = 4;
        UART_DMA_Buffer[UART_RxIndex] = data;
        __COMPILER_BARRIER();
        UART_RxIndex++;
    }
}

void BUART_Handler(void)
{
    BuartIOctl(UART_IOCTL_RXINT_CLR, 0);
    BuartIOctl(UART_IOCTL_TXINT_CLR, 0);
    UART_RxDrain();
}

void UART_Send(const void *pBuffer, uint32_t Size)
{
    // Waits for room in the transmit FIFO, which empties with or without a cable
    BuartSend((uint8_t *)pBuffer, Size);
}

void UART_LogSend(const void *pBuffer, uint32_t Size)
{
    if (UART_IsLogEnabled) {
        UART_Send(pBuffer, Size);
    }
}

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    static uint8_t UART_K5ViewerReadIndex;
    static ParseState_t UART_K5ViewerState;

    void UART_K5ViewerDiscardInput(void)
    {
        UART_K5ViewerReadIndex = UART_RxWriteIndex();
        memset(&UART_K5ViewerState, 0, sizeof(UART_K5ViewerState));
    }

    bool UART_IsCableConnected(void) {
        bool connected = false;

        const uint8_t write_ptr = UART_RxWriteIndex();
        __COMPILER_BARRIER();   // ring filled by an interrupt: read the bytes after write_ptr

        while (UART_K5ViewerReadIndex != write_ptr)
        {
            // The index wraps naturally at 256 since it is uint8_t.
            uint8_t b = UART_DMA_Buffer[UART_K5ViewerReadIndex++];

            if(KEYBOARD_ProcessProtocolByte(&UART_K5ViewerState, b))
                connected = true;
        }

        return connected;
    }
#endif
