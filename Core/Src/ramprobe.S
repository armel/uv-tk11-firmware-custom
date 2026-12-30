.syntax unified
.cpu cortex-m3
.thumb

/*
 * Accesses to RAM that may not exist (App/driver/ramprobe.c).
 *
 * An address without memory behind it raises a bus fault, which ends up in
 * HardFault_Handler. While RAMPROBE_State is set, that handler skips the access
 * and notes the fault instead of stopping the program. Everything happens in
 * registers with the interrupts masked, so that the cell under test may well be
 * the mirror of a variable or of the stack: it is restored before anybody looks.
 *
 * The accesses must be 4 bytes long (.w): the handler skips exactly that.
 */
#ifdef ENABLE_FEAT_F4HWN_MEMORY_MAP

#define STATE_IDLE      0
#define STATE_PROBING   1
#define STATE_FAULT     2

.section .bss.RAMPROBE_State, "aw", %nobits
.align 2
RAMPROBE_State:
    .space 4

/* bool RAMPROBE_CanRead(uint32_t Address) */
.section .text.RAMPROBE_CanRead, "ax"
.global RAMPROBE_CanRead
.type RAMPROBE_CanRead, %function
.thumb_func
RAMPROBE_CanRead:
    ldr   r3, =RAMPROBE_State
    mrs   r12, primask
    cpsid i
    movs  r1, #STATE_PROBING
    str   r1, [r3]
    dsb
    ldr.w r2, [r0]
    dsb
    ldr   r0, [r3]
    movs  r1, #STATE_IDLE
    str   r1, [r3]
    dsb
    msr   primask, r12
    subs  r0, #STATE_PROBING    /* 0: no fault */
    clz   r0, r0
    lsrs  r0, r0, #5            /* 1 if it was 0, else 0 */
    bx    lr

/* bool RAMPROBE_Exchange(uint32_t Address, uint32_t Other, uint32_t Pattern,
 *                        uint32_t Seen[3])
 *
 * Writes Pattern at Address, then puts the previous value back. Seen: the word at
 * Other before and during that, and the word at Address during that. */
.section .text.RAMPROBE_Exchange, "ax"
.global RAMPROBE_Exchange
.type RAMPROBE_Exchange, %function
.thumb_func
RAMPROBE_Exchange:
    push  {r4-r8, lr}
    ldr   r8, =RAMPROBE_State
    mrs   r12, primask
    cpsid i
    movs  r4, #STATE_PROBING
    str   r4, [r8]
    dsb
    ldr.w r4, [r1]              /* Other, before */
    ldr.w r5, [r0]              /* value to put back */
    str.w r2, [r0]
    dsb
    ldr.w r6, [r1]              /* Other, during */
    ldr.w r7, [r0]              /* read back */
    str.w r5, [r0]
    dsb
    ldr   r0, [r8]
    movs  r1, #STATE_IDLE
    str   r1, [r8]
    dsb
    msr   primask, r12
    str   r4, [r3]
    str   r6, [r3, #4]
    str   r7, [r3, #8]
    subs  r0, #STATE_PROBING
    clz   r0, r0
    lsrs  r0, r0, #5
    pop   {r4-r8, pc}

/* Interrupted frame: r0-r3, r12, lr, pc at +24, xpsr. There is no process stack. */
.section .text.HardFault_Handler, "ax"
.global HardFault_Handler
.type HardFault_Handler, %function
.thumb_func
HardFault_Handler:
    ldr   r0, =RAMPROBE_State
    ldr   r1, [r0]
    cbz   r1, 2f                /* a real crash: stop here, like Unexpected_Handler */
    movs  r1, #STATE_FAULT
    str   r1, [r0]
    ldr   r0, =0xE000ED28       /* CFSR, then HFSR: write ones to clear */
    ldr   r1, [r0]
    str   r1, [r0]
    ldr   r2, [r0, #4]
    str   r2, [r0, #4]
    lsls  r1, r1, #21           /* IMPRECISERR, bit 10: the access is already over */
    bmi   1f
    ldr   r1, [sp, #24]
    adds  r1, #4
    str   r1, [sp, #24]
1:  bx    lr
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
2:  b.w   APP_Fault             /* unless an app is running, see appcall.S */
#else
2:  b     2b
#endif

#endif
