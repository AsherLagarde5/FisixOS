    /* test10_pf: demand paging. Build 4-level page tables that
     * identity-map VA 0..0x1FFFFF but deliberately leave VA 0x400000
     * unmapped, install a #PF handler (vector 14) in the IDT, enable
     * paging, then touch VA 0x400000. The #PF handler maps the page
     * (PT2[0] = 0x20003) and IRETs; the faulting store re-executes
     * and succeeds. Also checks CR2 holds the faulting VA.
     * Exit 90 on success, 99 on failure. */
    .text
    .globl _start
_start:
    /* IDT entry for vector 14 (#PF) at 0x35000 + 14*16 = 0x350E0.
     * 16-byte gate: offset_lo | (0x10 << 16) | (0x8E << 40) |
     * (offset_mid << 48), offset_hi. 0x8E = present, DPL 0,
     * interrupt gate. */
    mov $0x350E0, %r12
    lea pf_handler(%rip), %rax
    mov %rax, %rbx
    and $0xFFFF, %rbx            /* offset_lo */
    mov %rax, %rcx
    shr $16, %rcx
    and $0xFFFF, %rcx
    shl $48, %rcx                /* offset_mid << 48 */
    or %rcx, %rbx
    mov $0x8E0000100000, %rcx    /* type 0x8E + selector 0x10 */
    or %rcx, %rbx
    mov %rbx, (%r12)             /* low qword */
    mov %rax, %rcx
    shr $32, %rcx
    mov %rcx, 8(%r12)            /* high qword: offset_hi, reserved 0 */
    /* LIDT descriptor at 0x35100: limit 0xFFF, base 0x35000 */
    mov $0x35100, %r12
    mov $0x350000FFF, %rax       /* limit | (base << 16) */
    mov %rax, (%r12)
    xor %rax, %rax
    mov %rax, 8(%r12)
    lidt (%r12)
    /* Tables (physical): PML4 0x30000, PDPT 0x31000, PD 0x32000,
     * PT1 0x33000 (identity-maps VA 0..0x1FFFFF), PT2 0x34000
     * (deliberately EMPTY: VA 0x400000 is unmapped until the
     * handler maps it). */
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
    /* Load CR3 */
    mov $0x30000, %rax
    mov %rax, %cr3
    /* Enable paging: CR0 |= PG|PE */
    mov %cr0, %rax
    mov $0x80000001, %rbx
    or %rbx, %rax
    mov %rax, %cr0
    /* --- paging is now on: every access below goes through the walker --- */
    /* Touch the unmapped VA 0x400000: store 0x5A there. This faults
     * (#PF); the handler maps VA 0x400000 -> PA 0x20000 and IRETs,
     * so the store re-executes and succeeds. */
    mov $0x400000, %r12
    mov $0x5A, %rax
    mov %rax, (%r12)             /* <-- faults here */
    /* Read it back via the VA */
    mov (%r12), %rax
    cmp $0x5A, %rax
    jne fail
    /* Read the same byte via the identity-mapped PA */
    mov $0x20000, %r13
    mov (%r13), %rax
    cmp $0x5A, %rax
    jne fail
    /* CR2 must hold the faulting VA (0x400000) */
    mov %cr2, %rax
    cmp $0x400000, %rax
    jne fail
    /* Success */
    mov $90, %rdi
    mov $60, %rax
    syscall
fail:
    mov $99, %rdi
    mov $60, %rax
    syscall

pf_handler:
    /* The #PF error code is on top of the stack ([RSP]). Map the
     * faulting page: PT2[0] = 0x20003 (PA 0x20000, present + RW).
     * The fault VA is in CR2 (0x400000); its PT2 is at 0x34000. */
    push %rax
    push %r12
    mov %cr2, %rax               /* fault VA (proves MOV from CR2 works) */
    mov $0x20003, %rax
    mov $0x34000, %r12
    mov %rax, (%r12)             /* PT2[0] = 0x20003 */
    pop %r12
    pop %rax
    add $8, %rsp                 /* discard the #PF error code */
    iretq
