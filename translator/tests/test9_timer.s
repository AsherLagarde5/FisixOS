    /* test9_timer: set up an IDT with a timer handler (vector 0x20),
     * program the local APIC timer via WRMSR, STI, and spin. The
     * handler increments a counter in guest memory; the main loop
     * checks the counter reached at least 5 ticks.
     * Exit 89 on success, 99 on failure. */
    .text
    .globl _start
_start:
    /* IDT entry for vector 0x20 at 0x35000 + 0x20*16 = 0x35200.
     * 16-byte gate: offset_lo | (0x10 << 16) | (0x8E << 40) |
     * (offset_mid << 48), offset_hi. 0x8E = present, DPL 0,
     * interrupt gate. */
    mov $0x35200, %r12
    lea handler(%rip), %rax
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
    /* APIC_BASE (0x1B): enable (bit 11) + base 0xFEE00000 */
    mov $0x1B, %rcx
    mov $0xFEE00800, %eax        /* 32-bit mov, zero-extends */
    xor %rdx, %rdx
    wrmsr
    /* SVR (0x80F): enable (bit 8) + spurious vector 0xFF */
    mov $0x80F, %rcx
    mov $0x1FF, %rax
    xor %rdx, %rdx
    wrmsr
    /* LVT Timer (0x832): vector 0x20, periodic (bit 17), unmasked */
    mov $0x832, %rcx
    mov $0x20020, %rax
    xor %rdx, %rdx
    wrmsr
    /* Divide (0x83E): divide by 1 */
    mov $0x83E, %rcx
    mov $0xB, %rax
    xor %rdx, %rdx
    wrmsr
    /* Timer Initial Count (0x838): 100 iterations per tick */
    mov $0x838, %rcx
    mov $100, %rax
    xor %rdx, %rdx
    wrmsr
    sti
    /* Spin ~200000 loop iterations. The timer fires every 100 fx_run
     * iterations, so the handler should run ~2000 times. */
    xor %rcx, %rcx
spin:
    inc %rcx
    cmp $200000, %rcx
    jne spin
    /* The handler counted ticks in memory at 0x36000. Need >= 5. */
    mov $0x36000, %r12
    mov (%r12), %rax
    cmp $5, %rax
    jae pass
    mov $99, %rdi
    mov $60, %rax
    syscall
pass:
    mov $89, %rdi
    mov $60, %rax
    syscall

handler:
    push %rax
    push %r12
    mov $0x36000, %r12
    mov (%r12), %rax
    inc %rax
    mov %rax, (%r12)
    pop %r12
    pop %rax
    iretq
