/* test3: call/ret, push/pop, stack-relative memory.
 * add2(40, 2) = 42, round-tripped through the stack and [rbp-8].
 * Expected exit code: 42. */
    .text
    .globl _start
_start:
    mov %rsp, %rbp
    mov $40, %rax
    mov $2, %rdi
    call add2
    push %rax
    mov $99, %rax
    pop %rbx
    mov %rbx, -8(%rbp)
    mov -8(%rbp), %rax
    mov %rax, %rdi
    mov $60, %rax
    syscall
add2:
    add %rdi, %rax
    ret
