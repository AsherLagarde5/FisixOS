    /* test7_paging: build 4-level page tables, enable paging, and
     * prove a non-identity mapping works.
     * Tables (physical): PML4 0x30000, PDPT 0x31000, PD 0x32000,
     * PT1 0x33000 (identity-maps VA 0..0x1FFFFF), PT2 0x34000.
     * PT2[0] maps VA 0x400000 -> PA 0x20000.
     * Exit 88 on success, 99 on any failed check. */
    .text
    .globl _start
_start:
    /* PML4[0] = 0x31003 (present|RW) -> PDPT */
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
    /* PD[2] = 0x34003 -> PT2 (covers VA 0x400000) */
    mov $0x34003, %rax
    mov $0x32000, %r12
    mov %rax, 16(%r12)
    /* PT1: identity-map 512 pages (VA 0..0x1FFFFF): PT1[i] = i*0x1000|3 */
    mov $0x33000, %r12
    xor %rcx, %rcx
    mov $3, %rax
pt1_loop:
    mov %rax, (%r12, %rcx, 8)
    add $0x1000, %rax
    inc %rcx
    cmp $512, %rcx
    jne pt1_loop
    /* PT2[0] = 0x20003 (VA 0x400000 -> PA 0x20000) */
    mov $0x20003, %rax
    mov $0x34000, %r12
    mov %rax, (%r12)
    /* Load CR3 */
    mov $0x30000, %rax
    mov %rax, %cr3
    /* Enable paging: CR0 |= PG|PE */
    mov %cr0, %rax
    mov $0x80000001, %rbx
    or %rbx, %rax
    mov %rax, %cr0
    /* --- paging is now on: every access below goes through the walker --- */
    /* Write 0x42 to VA 0x400000 */
    mov $0x42, %rax
    mov $0x400000, %r12
    mov %rax, (%r12)
    /* Read it back via the VA */
    mov (%r12), %rax
    cmp $0x42, %rax
    jne fail
    /* Read the same byte via the identity-mapped PA */
    mov $0x20000, %r12
    mov (%r12), %rax
    cmp $0x42, %rax
    jne fail
    /* Write 0x77 via the PA, read via the VA */
    mov $0x77, %rax
    mov %rax, (%r12)
    mov $0x400000, %r12
    mov (%r12), %rax
    cmp $0x77, %rax
    jne fail
    /* CR3 still reads back as 0x30000 */
    mov %cr3, %rax
    cmp $0x30000, %rax
    jne fail
    /* CR0 has PG set (bit 31) */
    mov %cr0, %rax
    mov %rax, %rbx
    shr $31, %rbx
    cmp $1, %rbx
    jne fail
    /* Success */
    mov $88, %rdi
    mov $60, %rax
    syscall
fail:
    mov $99, %rdi
    mov $60, %rax
    syscall
