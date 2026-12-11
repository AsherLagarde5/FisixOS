/* fx_trampoline: call a generated ARM64 block.
 *
 * uint64_t fx_trampoline(fx_cpu *cpu [x0], void *code [x1])
 *
 * Saves every host callee-saved register (the generated block uses
 * x19-x28 and x29 as guest registers and may clobber them), calls the
 * block with x0 = cpu*, and returns the next guest RIP (in x0).
 * The generated block itself never touches the host stack except
 * through BLR to fx_hostcall, which follows the normal ABI.
 */
    .text
    .globl fx_trampoline
    .type fx_trampoline, %function
fx_trampoline:
    stp x19, x20, [sp, #-96]!
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    blr x1
    ldp x29, x30, [sp, #80]
    ldp x27, x28, [sp, #64]
    ldp x25, x26, [sp, #48]
    ldp x23, x24, [sp, #32]
    ldp x21, x22, [sp, #16]
    ldp x19, x20, [sp], #96
    ret
    .size fx_trampoline, .-fx_trampoline
