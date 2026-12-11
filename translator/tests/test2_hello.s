/* test2: write() a message via syscall, then exit(42).
 * Exercises LEA + RIP-relative addressing and guest-memory
 * translation for the write buffer. Expected stdout:
 *   HELLO FROM X86
 * Expected exit code: 42. */
    .text
    .globl _start
_start:
    mov $1, %rax
    mov $1, %rdi
    lea msg(%rip), %rsi
    mov $len, %rdx
    syscall
    mov $42, %rdi
    mov $60, %rax
    syscall
msg:
    .ascii "HELLO FROM X86\n"
len = . - msg
