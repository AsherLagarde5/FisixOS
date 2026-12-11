    .text
    .globl _start
_start:
    movz x0, #0x1234
    movk x0, #0x5678, lsl #16
    movz x1, #0x7788
    movk x1, #0x5566, lsl #16
    movk x1, #0x3344, lsl #32
    movk x1, #0x1122, lsl #48
    mov x2, x3
    mov w2, w3
    add x0, x1, x2
    adds x0, x1, x2
    add w0, w1, w2
    sub x0, x1, x2
    subs x0, x1, x2
    add x0, x1, x2, lsl #3
    add x0, x1, #100
    adds x0, x1, #100
    add w0, w1, #100
    sub x0, x1, #100
    subs x0, x1, #100
    and x0, x1, x2
    ands x0, x1, x2
    orr x0, x1, x2
    orr w0, w1, w2
    eor x0, x1, x2
    cmp x1, x2
    cmp w1, w2
    cmp x1, #7
    tst x1, x2
    sxtw x0, w1
    lsl x0, x1, #4
    lsr x0, x1, #4
    asr x0, x1, #4
    lsl w0, w1, #4
    lslv x0, x1, x2
    lsrv x0, x1, x2
    asrv x0, x1, x2
    ldr x0, [x1, #16]
    str x0, [x1, #16]
    ldr w0, [x1, #16]
    str w0, [x1, #16]
    ldr x0, [x1, x2]
    str x0, [x1, x2]
    ldr w0, [x1, x2]
    str w0, [x1, x2]
    str x0, [x1, #-8]!
    ldr x0, [x1], #8
    mrs x0, nzcv
    msr nzcv, x0
    blr x1
    ret
    mul x0, x1, x2
    mul w0, w1, w2
    ubfm x0, x1, #0, #7
    ubfm x0, x1, #0, #15
    ldrb w0, [x1, #16]
    ldrh w0, [x1, #16]
    ldrb w0, [x1]
    ldrh w0, [x1]
    b.eq 1f
    mov x0, x0
1:
    ret
