.syntax unified
.cpu cortex-m3
.thumb

/* Runs an overlay app (App/apps/app_overlay.c), and comes back when it crashes.
 *
 * bool APP_Call(uint32_t Entry, const app_api_t *Api): calls Entry (Thumb bit set) with Api.
 * True when the app returned by itself.
 *
 * APP_CallSp holds the stack of the caller while an app runs, else 0. The hard fault
 * handler then does not return to the app, but to the end of APP_Call(), with that stack:
 * the one of the app may be what went wrong. A fault inside an interrupt is not the app's
 * own: the radio stops there, as it does without any app. */
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS

.section .bss.APP_CallSp, "aw", %nobits
.align 2
.global APP_CallSp
APP_CallSp:
    .space 4

.section .text.APP_Call, "ax"
.global APP_Call
.type APP_Call, %function
.thumb_func
APP_Call:
    push  {r3-r11, lr}          /* 40 bytes: the stack stays aligned on 8 */
    ldr   r4, =APP_CallSp
    str   sp, [r4]
    mov   r2, r0
    mov   r0, r1
    blx   r2
    movs  r0, #1
APP_CallEnd:
    ldr   r4, =APP_CallSp       /* the app may have changed r4 */
    movs  r1, #0
    str   r1, [r4]
    pop   {r3-r11, pc}

/* Where the fault handler returns to: r0-r3 are 0 */
.global APP_Crashed
.type APP_Crashed, %function
.thumb_func
APP_Crashed:
    cpsie i                     /* the app may have masked the interrupts */
    b     APP_CallEnd

/* From HardFault_Handler, with the stack and lr untouched */
.section .text.APP_Fault, "ax"
.global APP_Fault
.type APP_Fault, %function
.thumb_func
APP_Fault:
    ldr   r0, =APP_CallSp
    ldr   r1, [r0]
    cbz   r1, 1f                /* no app: a real crash */
    tst   lr, #8
    beq   1f                    /* in an interrupt */
    ldr   r0, =0xE000ED28       /* CFSR, then HFSR: write ones to clear */
    ldr   r2, [r0]
    str   r2, [r0]
    ldr   r2, [r0, #4]
    str   r2, [r0, #4]
    /* The frame to return with, below the stack APP_Call() had */
    subs  r1, #32
    movs  r2, #0
    str   r2, [r1, #0]          /* r0 */
    str   r2, [r1, #4]          /* r1 */
    str   r2, [r1, #8]          /* r2 */
    str   r2, [r1, #12]         /* r3 */
    str   r2, [r1, #16]         /* r12 */
    str   r2, [r1, #20]         /* lr */
    ldr   r2, =APP_Crashed
    bic   r2, r2, #1
    str   r2, [r1, #24]         /* pc */
    mov   r2, #0x01000000
    str   r2, [r1, #28]         /* xPSR: Thumb */
    mov   sp, r1
    ldr   lr, =0xFFFFFFF9       /* to the program, main stack */
    bx    lr
1:  b     1b

#ifndef ENABLE_FEAT_F4HWN_MEMORY_MAP
.global HardFault_Handler
.thumb_set HardFault_Handler, APP_Fault
#endif

#endif
