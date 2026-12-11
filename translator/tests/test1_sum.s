/* test1: sum 1..10 with a loop. Expected exit code: 55. */
    .text
    .globl _start
_start:
    mov $0, %rax
    mov $1, %rcx
loop:
    add %rcx, %rax
    inc %rcx
    cmp $11, %rcx
    jne loop
    mov %rax, %rdi
    mov $60, %rax
    syscall
