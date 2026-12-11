/* test4: 32-bit ops, AND/OR/XOR/TEST, shifts, MOVSXD, SIB addressing.
 * 0xFF & 0x0F = 0x0F; <<4 = 0xF0; ^0xFF = 0x0F; |0x30 = 0x3F (63).
 * table[5] (8-byte entries) = 50. Expected exit code: 50.
 * Exit code 99 means a check failed. */
    .text
    .globl _start
_start:
    mov $0xFF, %eax
    mov $0x0F, %ecx
    and %ecx, %eax
    shl $4, %rax
    mov $0xFF, %edx
    xor %edx, %eax
    or $0x30, %eax
    test %eax, %eax
    jz fail
    cmp $63, %eax
    jne fail
    mov $5, %r8d
    movslq %r8d, %r9
    lea table(%rip), %r10
    mov (%r10,%r9,8), %rbx
    cmp $50, %rbx
    jne fail
    mov %rbx, %rdi
    mov $60, %rax
    syscall
fail:
    mov $99, %rdi
    mov $60, %rax
    syscall
table:
    .quad 0,10,20,30,40,50,60,70
