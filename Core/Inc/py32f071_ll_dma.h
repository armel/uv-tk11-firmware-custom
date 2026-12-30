/* app/uart.c asks the PY32 DMA how many bytes are left in the 256-byte receive
 * ring. The TK11 fills the same ring from an interrupt (driver/uart.c): answer
 * with the equivalent down-counter, so app/uart.c stays unmodified. */
#ifndef COMPAT_PY32F071_LL_DMA_H
#define COMPAT_PY32F071_LL_DMA_H

#include "driver/ap8048.h"
#include "driver/uart.h"

#define LL_DMA_GetDataLength(Dma, Channel) \
    (sizeof(UART_DMA_Buffer) - UART_RxWriteIndex())

#endif
