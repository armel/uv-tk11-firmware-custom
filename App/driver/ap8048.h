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
 * MVSilicon AP8048 (Cortex-M3) as wired in the Quansheng TK11.
 *
 * Only what the drivers of this port need: interrupt numbers, GPIO registers
 * and the prototypes of the vendor library (Drivers/AP8048_Driver/driver.a) functions in use.
 */

#ifndef DRIVER_AP8048_H
#define DRIVER_AP8048_H

#include <stdbool.h>
#include <stdint.h>

typedef enum IRQn {
    NonMaskableInt_IRQn   = -14,
    HardFault_IRQn        = -13,
    MemoryManagement_IRQn = -12,
    BusFault_IRQn         = -11,
    UsageFault_IRQn       = -10,
    SVCall_IRQn           = -5,
    DebugMonitor_IRQn     = -4,
    PendSV_IRQn           = -2,
    SysTick_IRQn          = -1,

    GPIO_IRQn             = 0,
    RTC_IRQn              = 1,
    IR_IRQn               = 2,
    FUART_IRQn            = 3,
    BUART_IRQn            = 4,
    PWC_IRQn              = 5,
    TIMER0_IRQn           = 6,
    USB_IRQn              = 7,
    DMA_CH0_IRQn          = 8,
    DMA_CH1_IRQn          = 9,
    DECODER_IRQn          = 10,
    SPIS_IRQn             = 11,
    SD_IRQn               = 12,
    SPIM_IRQn             = 13,
    TIMER1_IRQn           = 14,
    WATCHDOG_IRQn         = 15,
} IRQn_Type;

#define __CM3_REV              0x0201u
#define __MPU_PRESENT          0u
#define __NVIC_PRIO_BITS       3u
#define __Vendor_SysTickConfig 0u

#include "core_cm3.h"

/* Not in this CMSIS release. */
#ifndef __COMPILER_BARRIER
    #define __COMPILER_BARRIER() __asm volatile("" ::: "memory")
#endif

/* Core clock once SystemInit() has run. The later switch from the DPLL to the
 * internal RC oscillator (SYSTEM_ConfigureClocks) only keeps it to some percent:
 * 49.0 and 49.7 MHz on the two radios measured. See SYSTICK_SetClock(). */
#define SystemCoreClock 48000000u

/* Lowest priority with 3 priority bits. */
#define IRQ_PRIORITY_LOWEST 7u

// ---------------------------------------------------------------------------
// GPIO
// ---------------------------------------------------------------------------

/* Register indexes used by the vendor library; address = base + index * 4. */
enum {
    GPIO_A_IN = 0x00, GPIO_A_OUT, GPIO_A_IE, GPIO_A_OE, GPIO_A_DS, GPIO_A_OUTDS, GPIO_A_PU, GPIO_A_PD,
    GPIO_B_IN = 0x0A, GPIO_B_OUT, GPIO_B_IE, GPIO_B_OE, GPIO_B_DS, GPIO_B_OUTDS, GPIO_B_PU, GPIO_B_PD,
    GPIO_C_IN = 0x14, GPIO_C_OUT, GPIO_C_IE, GPIO_C_OE, GPIO_C_DS, GPIO_C_OUTDS, GPIO_C_PU, GPIO_C_PD,
};

#define AP8048_GPIO_REG(Index)      (*(volatile uint32_t *)(0x40002000u + (Index) * 4u))

/* Bit-band alias of one bit of a GPIO register: a single atomic access, where
 * the library functions walk through the 32 bits of the mask. */
#define AP8048_GPIO_BIT_ADDR(Index, Bit) \
    (0x42000000u + ((0x2000u + (Index) * 4u) << 5) + ((uint32_t)(Bit) << 2))
#define AP8048_GPIO_BIT(Index, Bit) \
    (*(volatile uint32_t *)AP8048_GPIO_BIT_ADDR(Index, Bit))

/* Gives a multiplexed pin back to the GPIO block (Gpio...IoConfig()). */
#define GPIO_RESTORE_TO_GENERAL_IO  0xFFu

void     GpioSetRegBits(uint8_t RegIndex, uint32_t GpioIndex);
void     GpioClrRegBits(uint8_t RegIndex, uint32_t GpioIndex);
uint32_t GpioGetReg(uint8_t RegIndex);
void     GpioSpimIoConfig(uint8_t Config);
void     GpioSwIoConfig(uint8_t Config);
void     GpioBuartTxIoConfig(uint8_t Config);
void     GpioBuartRxIoConfig(uint8_t Config);

// ---------------------------------------------------------------------------
// Clocks, watchdog, cache
// ---------------------------------------------------------------------------

#define BUART_CLK_EN        (1u << 0)
#define SPIM_CLK_EN         (1u << 8)
#define TIMER0_CLK_EN       (1u << 10)
#define TIMER1_CLK_EN       (1u << 11)
#define GPIO_CLK_GATE_EN    (1u << 11)

void     ClkModuleEn(uint32_t Module);
void     ClkModuleGateEn(uint32_t Module);
void     ClkModuleDivSet(uint32_t Div);
uint32_t ClkModuleDivGet(void);
uint32_t ClkModuleClkSelGet(void);
void     ClkSwitchDpllToRc(void);
void     ClkDpllClose(void);
uint32_t RC48MHzTrimBy1MHz(void);   // RC oscillator in Hz, measured in factory; 0 if unknown
uint32_t ClkUseOsc32kCheckRc48m(void);  // the same, measured now; 0 after 1 s without the crystal

void     WdgDis(void);
void     CacheInit(void);

/* Busy wait calibrated by loops_per_tick for the 96 MHz reset clock. */
extern uint32_t loops_per_tick;
void     __udelay(uint32_t Us);

/* 1 ms tick of the library timeouts, to be called from SysTick_Handler(). */
void     systick_interrupt(void);

// ---------------------------------------------------------------------------
// Peripherals
// ---------------------------------------------------------------------------

#define SPIM_CLK_DIV_1M5    4u

void     SpiMasterInit(uint8_t Mode, uint8_t ClkDiv);
void     SpiMasterSendByte(uint8_t Data);

void     Timer0Set(uint32_t Us);
void     Timer0IntClr(void);
void     Timer0Close(void);
void     Timer1Set(uint32_t Us);
uint32_t Timer1GetTime(void);  // elapsed clock cycles since the last reload
void     Timer1IntClr(void);
void     Timer1Close(void);

#define ADC_CHANNEL_B24     7u
#define ADC_CHANNEL_B25     8u

void     SarAdcGpioSel(uint8_t Channel);
uint16_t SarAdcChannelGetValue(uint8_t Channel);
void     SarAdcLdoinVolInit(void);
uint16_t SarAdcGetGpioVoltage(uint8_t Channel);

enum {
    UART_IOCTL_RXFIFO_CLR   = 5,
    UART_IOCTL_DISENRX_SET  = 6,
    UART_IOCTL_RXINT_SET    = 8,
    UART_IOCTL_TXINT_SET    = 10,
    UART_IOCTL_RXINT_CLR    = 11,
    UART_IOCTL_TXINT_CLR    = 13,
};

int32_t  BuartInit(uint32_t BaudRate, uint8_t DatumBits, uint8_t Parity, uint8_t StopBits);
int32_t  BuartIOctl(int32_t Cmd, uint32_t Arg);
int32_t  BuartSend(uint8_t *pBuffer, uint32_t Size);
int32_t  BuartRecv(uint8_t *pBuffer, uint32_t Size, uint32_t WaitMs);

typedef struct __attribute__((packed)) {
    uint8_t  Mid;
    uint16_t Did;
    uint8_t  SqiModeFlag;
    uint8_t  SqiWriteFlag;
    uint32_t Capacity;
    uint8_t  Reserved[5];
} SPI_FLASH_INFO;

#define IOCTL_FLASH_UNPROTECT 2u

/* All of them return 0 on success. */
void     SpiFlashInfoInit(void);
int32_t  SpiFlashGetInfo(SPI_FLASH_INFO *pInfo);
int32_t  SpiFlashRead(uint32_t Offset, uint8_t *pBuffer, uint32_t Size);
int32_t  SpiFlashWrite(uint32_t Offset, uint8_t *pBuffer, uint32_t Size);
int32_t  SpiFlashErase(uint32_t Offset, uint32_t Size);
int32_t  SpiFlashIOCtl(uint32_t Cmd, ...);

#endif
