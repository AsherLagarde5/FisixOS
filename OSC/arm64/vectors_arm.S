    /* FisixOS ARM64 exception vectors (VBAR_EL1).
     * License: GPLv2 (see ../../LICENSE).
     * 16 entries, 128 bytes each, 2048-byte aligned. Each entry
     * branches to a common handler that saves all general-purpose
     * registers, calls the C handler in exception.c, restores and
     * does eret. ELR_EL1 / ESR_EL1 / FAR_EL1 are read by the C
     * handler itself, so they are not saved here.
     */
    .section .vectors, "ax"
    .balign 2048
    .global vectors
vectors:

    .macro SAVE_REGS
    sub sp, sp, #256
    stp x0, x1, [sp, #0]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp x8, x9, [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x19, [sp, #144]
    stp x20, x21, [sp, #160]
    stp x22, x23, [sp, #176]
    stp x24, x25, [sp, #192]
    stp x26, x27, [sp, #208]
    stp x28, x29, [sp, #224]
    str x30, [sp, #240]
    .endm

    .macro RESTORE_REGS
    ldp x0, x1, [sp, #0]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp x8, x9, [sp, #64]
    ldp x10, x11, [sp, #80]
    ldp x12, x13, [sp, #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldp x18, x19, [sp, #144]
    ldp x20, x21, [sp, #160]
    ldp x22, x23, [sp, #176]
    ldp x24, x25, [sp, #192]
    ldp x26, x27, [sp, #208]
    ldp x28, x29, [sp, #224]
    ldr x30, [sp, #240]
    add sp, sp, #256
    eret
    .endm

    /* Current EL, SP_EL0: synchronous */
    .balign 128
    b handle_sync
    /* Current EL, SP_EL0: IRQ */
    .balign 128
    b handle_irq
    /* Current EL, SP_EL0: FIQ */
    .balign 128
    b handle_fiq
    /* Current EL, SP_EL0: SError */
    .balign 128
    b handle_serror

    /* Current EL, SP_ELx: synchronous */
    .balign 128
    b handle_sync
    /* Current EL, SP_ELx: IRQ */
    .balign 128
    b handle_irq
    /* Current EL, SP_ELx: FIQ */
    .balign 128
    b handle_fiq
    /* Current EL, SP_ELx: SError */
    .balign 128
    b handle_serror

    /* Lower EL, AArch64: synchronous */
    .balign 128
    b handle_sync
    /* Lower EL, AArch64: IRQ */
    .balign 128
    b handle_irq
    /* Lower EL, AArch64: FIQ */
    .balign 128
    b handle_fiq
    /* Lower EL, AArch64: SError */
    .balign 128
    b handle_serror

    /* Lower EL, AArch32: synchronous */
    .balign 128
    b handle_sync
    /* Lower EL, AArch32: IRQ */
    .balign 128
    b handle_irq
    /* Lower EL, AArch32: FIQ */
    .balign 128
    b handle_fiq
    /* Lower EL, AArch32: SError */
    .balign 128
    b handle_serror

    .section .text
    .global handle_sync
    .global handle_irq
    .global handle_fiq
    .global handle_serror
handle_sync:
    SAVE_REGS
    bl exception_sync
    RESTORE_REGS
handle_irq:
    SAVE_REGS
    bl exception_irq
    RESTORE_REGS
handle_fiq:
    SAVE_REGS
    bl exception_fiq
    RESTORE_REGS
handle_serror:
    SAVE_REGS
    bl exception_serror
    RESTORE_REGS
