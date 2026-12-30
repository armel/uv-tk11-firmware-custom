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

/* Start of the program: what the bootloader of the TK11 expects at 0x8000, then the reset. */

    .syntax unified
    .cpu cortex-m3
    .thumb

    .section .text.Unexpected_Handler, "ax"
    .type Unexpected_Handler, %function
Unexpected_Handler:
    b     Unexpected_Handler

/* One vector: the function of that name if the firmware has one, else the loop above. */
    .macro vector handler
    .weak \handler
    .thumb_set \handler, Unexpected_Handler
    .word \handler
    .endm

    .section .vectors, "a"
    .word _stack_top
    .word Reset_Handler
    vector NMI_Handler
    vector HardFault_Handler
    vector MemManage_Handler
    vector BusFault_Handler
    vector UsageFault_Handler
    .word 0, 0, 0, 0
    vector SVC_Handler
    vector DebugMon_Handler
    .word 0
    vector PendSV_Handler
    vector SysTick_Handler
    /* The interrupts of the AP8048, in the order of IRQn_Type in App/driver/ap8048.h */
    vector GPIO_Handler
    vector RTC_Handler
    vector IR_Handler
    vector FUART_Handler
    vector BUART_Handler
    vector PWC_Handler
    vector TIMER0_Handler
    vector USB_Handler
    vector DMA_CH0_Handler
    vector DMA_CH1_Handler
    vector DECODER_Handler
    vector SPIS_Handler
    vector SD_Handler
    vector SPIM_Handler
    vector TIMER1_Handler
    vector WATCHDOG_Handler

/* 0x80 to 0xFF, with the values of the official firmware. cmake/check_image.py checks them. */
    .section .image_header, "a"
    .word 0xFFFFFFFF                /* 0x80: size of the program, not checked */
    .word 0xFFFFFFFF, 0xFFFFFFFF
    .word 0x00100000, 0x001A0000    /* 0x8C: where MVSilicon's kit keeps constants and user data */
    .word 0x01000212                /* 0x94: version of that kit */
    .word 0xFFFFFFFF                /* 0x98: checksum of the program, not checked */
    .word 0xB0BEBDC9                /* 0x9C: without this mark, the bootloader starts nothing */
    .word 0x00000706                /* 0xA0: tuning of the 32 kHz crystal */
    .balign 128, 0xFF

    .section .text.Reset_Handler, "ax"
    .global Reset_Handler
    .type Reset_Handler, %function
Reset_Handler:
    cpsid i                         /* the bootloader may leave its interrupts on */
    ldr   sp, =_stack_top

    ldr   r0, =_sidata              /* the variables that have an initial value */
    ldr   r1, =_sdata
    ldr   r2, =_edata
    b     2f
1:  ldmia r0!, {r3}
    stmia r1!, {r3}
2:  cmp   r1, r2
    blo   1b

    ldr   r1, =_sbss                /* the others start at 0 */
    ldr   r2, =_ebss
    movs  r3, #0
    b     4f
3:  stmia r1!, {r3}
4:  cmp   r1, r2
    blo   3b

    cpsie i
    bl    SystemInit
    bl    Main
5:  b     5b
