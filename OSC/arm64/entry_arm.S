    /* FisixOS ARM64 entry.
     * License: GPLv2 (see ../../LICENSE).
     * QEMU -kernel (or any ARM64 loader) enters here with x0 = DTB
     * address (QEMU virt) or 0. Runs at whatever EL QEMU/firmware
     * hands us: EL2 on QEMU virt with virtualization, EL1 on some
     * loaders. Drops EL2 -> EL1 (and EL3 -> EL2 -> EL1 if present),
     * installs VBAR_EL1, zeroes BSS, sets up SP_EL1, saves the DTB
     * pointer, then calls arm_kernel_main().
     * No MMU is enabled in this stage: all addresses are physical.
     * That is a deliberate, documented limitation (see README.md).
     */
    .section .text
    .global _start
    .type _start, @function
_start:
    /* Save the DTB pointer before anything clobbers x0. */
    mov x19, x0

    /* Which EL are we in? CurrentEL bits [3:2]. */
    mrs x0, CurrentEL
    lsr x0, x0, #2
    cmp x0, #3
    b.eq el3_drop
    cmp x0, #2
    b.eq el2_drop
    cmp x0, #1
    b.eq el1_setup
    /* EL0: cannot run a kernel here. Hang. */
    b .hang

el3_drop:
    /* EL3 -> EL2: AArch64 EL2, non-secure. Then fall through to
     * the EL2 drop below. */
    mov x0, #(1 << 10)      /* RW: EL2 is AArch64 */
    orr x0, x0, #(1 << 0)   /* NS: EL2 non-secure */
    msr SCR_EL3, x0
    mov x0, #0x3c4          /* EL2h, DAIF masked */
    msr SPSR_EL3, x0
    adr x0, el2_drop
    msr ELR_EL3, x0
    eret

el2_drop:
    /* HCR_EL2.RW: EL1 is AArch64. FP is not used
     * (-mgeneral-regs-only), so CPTR_EL2 is left alone. */
    mov x0, #(1 << 31)
    msr HCR_EL2, x0
    /* CNTHCTL_EL2: let EL1 read the physical/virtual counters. */
    mov x0, #3              /* EL1PCTEN | EL1PCEN */
    msr CNTHCTL_EL2, x0
    /* CNTVOFF_EL2 = 0 so the virtual counter matches physical. */
    msr CNTVOFF_EL2, xzr
    mov x0, #0x3c5          /* EL1h, DAIF masked */
    msr SPSR_EL2, x0
    adr x0, el1_setup
    msr ELR_EL2, x0
    eret

el1_setup:
    /* Use SP_EL1, and give SP_EL0 the same stack so the
     * SP_EL0 vector group also has a valid stack if taken. */
    msr SPSel, #1
    ldr x0, =stack_top
    mov sp, x0
    msr SPSel, #0
    ldr x0, =stack_top
    mov sp, x0
    msr SPSel, #1

    /* Install the exception vector table. */
    adr x0, vectors
    msr VBAR_EL1, x0
    isb

    /* Zero BSS. */
    ldr x0, =__bss_start
    ldr x1, =__bss_end
1:
    cmp x0, x1
    b.hs 2f
    str xzr, [x0], #8
    b 1b
2:
    /* Hand the saved DTB pointer to C. */
    mov x0, x19
    ldr x1, =arm_dtb_ptr
    str x0, [x1]

    bl arm_kernel_main
.hang:
    wfi
    b .hang

    .section .bss
    .align 16
    .global arm_dtb_ptr
arm_dtb_ptr:
    .skip 8
stack_bottom:
    .skip 65536
stack_top:
