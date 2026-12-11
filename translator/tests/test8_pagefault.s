    /* test8_pagefault: same page-table setup as test7, then touch an
     * unmapped VA (0x800000). The run must halt with a page fault
     * (exit 0xFE). Expected exit code 254. */
    .text
    .globl _start
_start:
    /* PML4[0] = 0x31003 -> PDPT */
    mov $0x31003, %rax
    mov $0x30000, %r12
    mov %rax, (%r12)
    /* PDPT[0] = 0x32003 -> PD */
    mov $0x32003, %rax
    mov $0x31000, %r12
    mov %rax, (%r12)
    /* PD[0] = 0x33003 -> PT1 */
    mov $0x33003, %rax
    mov $0x32000, %r12
    mov %rax, (%r12)
    /* PT1: identity-map 512 pages (VA 0..0x1FFFFF) */
    mov $0x33000, %r12
    xor %rcx, %rcx
    mov $3, %rax
pt1_loop:
    mov %rax, (%r12, %rcx, 8)
    add $0x1000, %rax
    inc %rcx
    cmp $512, %rcx
    jne pt1_loop
    /* Load CR3, enable paging */
    mov $0x30000, %rax
    mov %rax, %cr3
    mov %cr0, %rax
    mov $0x80000001, %rbx
    or %rbx, %rax
    mov %rax, %cr0
    /* VA 0x800000 is not mapped anywhere: this read must fault. */
    mov $0x800000, %r12
    mov (%r12), %rax
    /* If we get here the fault did not happen: fail loudly. */
    mov $99, %rdi
    mov $60, %rax
    syscall
