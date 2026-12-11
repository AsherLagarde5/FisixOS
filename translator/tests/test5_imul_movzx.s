/* test5: IMUL (reg/reg, imm32, imm8, mem) and MOVZX (byte/word, reg/mem).
 * Checks: movzx byte 0xAB (no sign extend), movzx word 0xCDEF,
 * movzx byte from memory 0x5A, movzx word from memory 0xBEEF,
 * imul 6*7=42, imul imm32 5*9=45, imul imm8 4*(-3)=-12,
 * imul mem qword 3*11=33, imul 64-bit 1000000*1000000=10^12 (>>32 = 232).
 * Expected exit code: 77. Exit code 99 means a check failed. */
    .text
    .globl _start
_start:
    mov $0xAB, %eax
    movzbq %al, %rbx
    cmp $0xAB, %rbx
    jne fail
    mov $0xCDEF, %ecx
    movzwq %cx, %rdx
    cmp $0xCDEF, %rdx
    jne fail
    lea table(%rip), %r10
    movzbq (%r10), %rsi
    cmp $0x5A, %rsi
    jne fail
    movzwq 2(%r10), %rdi
    cmp $0xBEEF, %rdi
    jne fail
    mov $6, %eax
    mov $7, %ecx
    imul %ecx, %eax
    cmp $42, %eax
    jne fail
    mov $5, %eax
    imul $9, %eax, %ecx
    cmp $45, %ecx
    jne fail
    mov $4, %r8d
    imul $-3, %r8d, %r9d
    cmp $-12, %r9d
    jne fail
    mov $3, %rax
    imul 12(%r10), %rax
    cmp $33, %rax
    jne fail
    mov $1000000, %rax
    mov $1000000, %rcx
    imul %rcx, %rax
    shr $32, %rax
    cmp $232, %rax
    jne fail
    mov $77, %rdi
    mov $60, %rax
    syscall
fail:
    mov $99, %rdi
    mov $60, %rax
    syscall
table:
    .byte 0x5A, 0x00
    .word 0xBEEF
    .quad 0, 11
