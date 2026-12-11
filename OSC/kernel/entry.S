.section .text
.code64
.global _start
.type _start, @function

/* The UEFI loader copies the raw kernel image but does not
 * zero .bss (it is not in the file). Without this, every
 * zero-initialised global (package count, ring-3 flags, ...)
 * starts as whatever the loader left in RAM, which once made
 * deb_install walk thousands of entries past its 8-package
 * registry and fault. Zero .bss here, before any C code runs.
 * The stack lives inside .bss, but nothing has been pushed
 * yet and this loop uses registers only, so it is safe. The
 * loader passes boot_info in RDI; the loop clobbers RDI, so
 * the pointer is saved in RBX across the loop and restored
 * before the call (losing it once made the kernel read a
 * garbage boot_info and reboot in ring3_init). */
_start:
    xor %rbp, %rbp
    lea stack_top(%rip), %rsp
    movq %rdi, %rbx
    lea __bss_start(%rip), %rdi
    lea __bss_end(%rip), %rsi
.Lbss_zero:
    cmpq %rsi, %rdi
    jae .Lbss_done
    movq $0, (%rdi)
    addq $8, %rdi
    jmp .Lbss_zero
.Lbss_done:
    movq %rbx, %rdi
    call kernel_startup

.hang:
    cli
    hlt
    jmp .hang

.section .note.GNU-stack,"",@progbits

.section .bss
.align 16
stack_bottom:
    .skip 131072
stack_top:
