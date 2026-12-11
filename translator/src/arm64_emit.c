/* ARM64 emitter implementation. */
#include "arm64_emit.h"

/* x86 reg -> AArch64 reg. Callee-saved x19-x28 + x29 hold the first ten,
 * caller-saved x9/x10/x13/x14/x15 hold the rest; the trampoline saves
 * every callee-saved register around a generated block, so the block
 * may use them freely. x18 = fx_cpu*, x11/x12/x16/x17 = scratch. */
static const uint32_t arm_reg[16] = {
    19, 20, 21, 22, 23, 24, 25, 26,  /* rax rcx rdx rbx rsp rbp rsi rdi */
    27, 28, 9, 10, 13, 14, 29, 15    /* r8  r9  r10 r11 r12 r13 r14 r15 */
};

uint32_t fx_arm_reg_for_x86(int x86reg) {
    return (x86reg >= 0 && x86reg < 16) ? arm_reg[x86reg] : 31;
}

void fx_emit_init(fx_emit *e, uint32_t *buf, size_t cap_words) {
    memset(e, 0, sizeof(*e));
    e->buf = buf; e->cap = cap_words;
    e->next_label = 0;
    for (int i = 0; i < 64; i++) e->labels[i] = -1;
    e->nfix = 0;
}

void fx_e_word(fx_emit *e, uint32_t w) {
    if (e->len >= e->cap) return; /* caller sizes buffers generously */
    e->buf[e->len++] = w;
}

int fx_emit_label(fx_emit *e) {
    int id = e->next_label++;
    if (id >= 64) id = 63;
    return id;
}
void fx_emit_place(fx_emit *e, int label) {
    if (label >= 0 && label < 64) e->labels[label] = (int)e->len;
}

void fx_emit_resolve(fx_emit *e) {
    for (int i = 0; i < e->nfix; i++) {
        int pos = e->fix[i].pos, lab = e->fix[i].label;
        if (lab < 0 || lab >= 64 || e->labels[lab] < 0) continue;
        int off = e->labels[lab] - pos; /* in words */
        if (e->fix[i].cond >= 0) {
            /* B.cond: imm19 = off */
            e->buf[pos] = (e->buf[pos] & 0xFF00001F) |
                          ((uint32_t)(off & 0x7FFFF) << 5);
        } else {
            /* B: imm26 = off */
            e->buf[pos] = (e->buf[pos] & 0xFC000000) |
                          ((uint32_t)(off & 0x3FFFFFF));
        }
    }
    e->nfix = 0;
}

/* ---- move-immediate ------------------------------------------------------ */
void fx_e_movz(fx_emit *e, int rd, uint16_t imm16, int shift) {
    fx_e_word(e, 0xD2800000u | ((uint32_t)(shift / 16) << 21) |
                   ((uint32_t)imm16 << 5) | (uint32_t)rd);
}
void fx_e_movk(fx_emit *e, int rd, uint16_t imm16, int shift) {
    fx_e_word(e, 0xF2800000u | ((uint32_t)(shift / 16) << 21) |
                   ((uint32_t)imm16 << 5) | (uint32_t)rd);
}
void fx_e_mov_imm64(fx_emit *e, int rd, uint64_t v) {
    int first = 1;
    for (int s = 0; s < 64; s += 16) {
        uint16_t chunk = (uint16_t)((v >> s) & 0xFFFF);
        if (first) { fx_e_movz(e, rd, chunk, s); first = 0; }
        else if (chunk) fx_e_movk(e, rd, chunk, s);
    }
}

/* ---- data processing (register) ------------------------------------------ */
static uint32_t dp_reg(uint32_t base, int rd, int rn, int rm, int sf) {
    return base | ((uint32_t)(sf & 1) << 31) |
           ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rd;
}
void fx_e_mov_reg(fx_emit *e, int rd, int rn, int sf) {
    /* ORR rd, xzr, rn */
    fx_e_word(e, dp_reg(0x2A000000u, rd, 31, rn, sf));
}
void fx_e_add_reg(fx_emit *e, int rd, int rn, int rm, int sf, int setflags) {
    fx_e_word(e, dp_reg(setflags ? 0x2B000000u : 0x0B000000u, rd, rn, rm, sf));
}
void fx_e_sub_reg(fx_emit *e, int rd, int rn, int rm, int sf, int setflags) {
    fx_e_word(e, dp_reg(setflags ? 0x6B000000u : 0x4B000000u, rd, rn, rm, sf));
}
void fx_e_add_shifted(fx_emit *e, int rd, int rn, int rm, int shift, int sf) {
    /* ADD rd, rn, rm, LSL #shift */
    fx_e_word(e, dp_reg(0x0B000000u, rd, rn, rm, sf) |
                   ((uint32_t)(shift & 63) << 10));
}
void fx_e_and_reg(fx_emit *e, int rd, int rn, int rm, int sf, int setflags) {
    fx_e_word(e, dp_reg(setflags ? 0x6A000000u : 0x0A000000u, rd, rn, rm, sf));
}
void fx_e_orr_reg(fx_emit *e, int rd, int rn, int rm, int sf) {
    fx_e_word(e, dp_reg(0x2A000000u, rd, rn, rm, sf));
}
void fx_e_eor_reg(fx_emit *e, int rd, int rn, int rm, int sf) {
    fx_e_word(e, dp_reg(0x4A000000u, rd, rn, rm, sf));
}
void fx_e_cmp_reg(fx_emit *e, int rn, int rm, int sf) {
    /* SUBS xzr, rn, rm */
    fx_e_word(e, dp_reg(0x6B000000u, 31, rn, rm, sf));
}
void fx_e_tst_reg(fx_emit *e, int rn, int rm, int sf) {
    /* ANDS xzr, rn, rm */
    fx_e_word(e, dp_reg(0x6A000000u, 31, rn, rm, sf));
}

/* ---- data processing (immediate) ----------------------------------------- */
static int imm12_ok(uint64_t v, int *shift_out) {
    if (v < 4096) { *shift_out = 0; return 1; }
    if ((v % 4096 == 0) && (v / 4096) < 4096) { *shift_out = 1; return 1; }
    return 0;
}
void fx_e_add_imm(fx_emit *e, int rd, int rn, uint64_t imm, int sf, int setflags) {
    int sh;
    if (imm12_ok(imm, &sh)) {
        uint32_t base = setflags ? 0x31000000u : 0x11000000u;
        fx_e_word(e, base | ((uint32_t)(sf & 1) << 31) |
                       ((uint32_t)sh << 22) |
                       ((uint32_t)(imm >> (sh ? 12 : 0)) << 10) |
                       ((uint32_t)rn << 5) | (uint32_t)rd);
    } else {
        fx_e_mov_imm64(e, FX_SCRATCH_IMM, imm);
        if (setflags) fx_e_add_reg(e, rd, rn, FX_SCRATCH_IMM, sf, 1);
        else fx_e_add_reg(e, rd, rn, FX_SCRATCH_IMM, sf, 0);
    }
}
void fx_e_sub_imm(fx_emit *e, int rd, int rn, uint64_t imm, int sf, int setflags) {
    int sh;
    if (imm12_ok(imm, &sh)) {
        uint32_t base = setflags ? 0x71000000u : 0x51000000u;
        fx_e_word(e, base | ((uint32_t)(sf & 1) << 31) |
                       ((uint32_t)sh << 22) |
                       ((uint32_t)(imm >> (sh ? 12 : 0)) << 10) |
                       ((uint32_t)rn << 5) | (uint32_t)rd);
    } else {
        fx_e_mov_imm64(e, FX_SCRATCH_IMM, imm);
        if (setflags) fx_e_sub_reg(e, rd, rn, FX_SCRATCH_IMM, sf, 1);
        else fx_e_sub_reg(e, rd, rn, FX_SCRATCH_IMM, sf, 0);
    }
}
void fx_e_cmp_imm(fx_emit *e, int rn, uint64_t imm, int sf) {
    /* SUBS xzr, rn, imm */
    fx_e_sub_imm(e, 31, rn, imm, sf, 1);
}

/* ---- shifts --------------------------------------------------------------- */
void fx_e_sxtw(fx_emit *e, int rd, int rn) {
    /* SXTW rd, rn : SBFM Xd, Xn, #0, #31 */
    fx_e_word(e, 0x93407C00u | ((uint32_t)rn << 5) | (uint32_t)rd);
}
void fx_e_ubfm(fx_emit *e, int rd, int rn, int immr, int imms, int sf) {
    /* UBFM rd, rn, #immr, #imms (gas prints UBFX for immr=0).
     * MOVZX byte: immr=0, imms=7; MOVZX word: immr=0, imms=15. */
    uint32_t base = sf ? 0xD3400000u : 0x53000000u;
    fx_e_word(e, base | ((uint32_t)(immr & 63) << 16) |
                   ((uint32_t)(imms & 63) << 10) |
                   ((uint32_t)rn << 5) | (uint32_t)rd);
}
void fx_e_mul_reg(fx_emit *e, int rd, int rn, int rm, int sf) {
    /* MUL rd, rn, rm = MADD rd, rn, rm, XZR */
    uint32_t base = sf ? 0x9B007C00u : 0x1B007C00u;
    fx_e_word(e, base | ((uint32_t)rm << 16) |
                   ((uint32_t)rn << 5) | (uint32_t)rd);
}
void fx_e_ldrb_off(fx_emit *e, int rt, int rn, int64_t off) {
    /* LDRB Wt, [Xn, #off] (byte offset, 0..4095); zero-extends to Xt. */
    fx_e_word(e, 0x39400000u | ((uint32_t)(off & 0xFFF) << 10) |
                   ((uint32_t)rn << 5) | (uint32_t)rt);
}
void fx_e_ldrh_off(fx_emit *e, int rt, int rn, int64_t off) {
    /* LDRH Wt, [Xn, #off] (off must be even, 0..8190); zero-extends. */
    fx_e_word(e, 0x79400000u | ((uint32_t)((off / 2) & 0xFFF) << 10) |
                   ((uint32_t)rn << 5) | (uint32_t)rt);
}
void fx_e_shift_imm(fx_emit *e, int kind, int rd, int rn, int amount, int sf) {
    int bits = sf ? 64 : 32;
    amount &= (bits - 1);
    if (amount == 0) { if (rd != rn) fx_e_mov_reg(e, rd, rn, sf); return; }
    if (kind == 0) { /* LSL: UBFM immr = bits-amount, imms = bits-1-amount */
        uint32_t base = sf ? 0xD3400000u : 0x53000000u;
        fx_e_word(e, base | ((uint32_t)((bits - amount) & 63) << 16) |
                       ((uint32_t)(bits - 1 - amount) << 10) |
                       ((uint32_t)rn << 5) | (uint32_t)rd);
    } else if (kind == 1) { /* LSR: UBFM immr = amount, imms = bits-1 */
        uint32_t base = sf ? 0xD3400000u : 0x53000000u;
        fx_e_word(e, base | ((uint32_t)amount << 16) |
                       ((uint32_t)(bits - 1) << 10) |
                       ((uint32_t)rn << 5) | (uint32_t)rd);
    } else { /* ASR: SBFM immr = amount, imms = bits-1 */
        uint32_t base = sf ? 0x93400000u : 0x13000000u;
        fx_e_word(e, base | ((uint32_t)amount << 16) |
                       ((uint32_t)(bits - 1) << 10) |
                       ((uint32_t)rn << 5) | (uint32_t)rd);
    }
}
void fx_e_shift_reg(fx_emit *e, int kind, int rd, int rn, int rm, int sf) {
    uint32_t base;
    if (kind == 0) base = 0x9AC02000u;       /* LSLV */
    else if (kind == 1) base = 0x9AC02400u;  /* LSRV */
    else base = 0x9AC02800u;                 /* ASRV */
    fx_e_word(e, base | ((uint32_t)(sf & 1) << 31) |
                   ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rd);
}

/* ---- loads / stores -------------------------------------------------------- */
void fx_e_ldr_off(fx_emit *e, int rt, int rn, int64_t off, int sf) {
    uint32_t base = sf ? 0xF9400000u : 0xB9400000u;
    int scale = sf ? 8 : 4;
    fx_e_word(e, base | ((uint32_t)((off / scale) & 0xFFF) << 10) |
                   ((uint32_t)rn << 5) | (uint32_t)rt);
}
void fx_e_str_off(fx_emit *e, int rt, int rn, int64_t off, int sf) {
    uint32_t base = sf ? 0xF9000000u : 0xB9000000u;
    int scale = sf ? 8 : 4;
    fx_e_word(e, base | ((uint32_t)((off / scale) & 0xFFF) << 10) |
                   ((uint32_t)rn << 5) | (uint32_t)rt);
}
void fx_e_ldr_reg(fx_emit *e, int rt, int rn, int rm, int sf) {
    uint32_t base = sf ? 0xF8606800u : 0xB8606800u;
    fx_e_word(e, base | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rt);
}
void fx_e_str_reg(fx_emit *e, int rt, int rn, int rm, int sf) {
    uint32_t base = sf ? 0xF8206800u : 0xB8206800u;
    fx_e_word(e, base | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rt);
}
void fx_e_str_pre(fx_emit *e, int rt, int rn, int imm9) {
    /* STR rt, [rn, #imm]! : 11111000000 imm9 00 rn rt */
    fx_e_word(e, 0xF8000C00u | ((uint32_t)(imm9 & 0x1FF) << 12) |
                   ((uint32_t)rn << 5) | (uint32_t)rt);
}
void fx_e_ldr_post(fx_emit *e, int rt, int rn, int imm9) {
    /* LDR rt, [rn], #imm : 11111000001 imm9 01 rn rt */
    fx_e_word(e, 0xF8400400u | ((uint32_t)(imm9 & 0x1FF) << 12) |
                   ((uint32_t)rn << 5) | (uint32_t)rt);
}

/* ---- control flow ---------------------------------------------------------- */
void fx_e_b_cond(fx_emit *e, int cond, int label) {
    if (e->nfix < 256) {
        e->fix[e->nfix].pos = (int)e->len;
        e->fix[e->nfix].label = label;
        e->fix[e->nfix].cond = cond;
        e->nfix++;
    }
    fx_e_word(e, 0x54000000u | (uint32_t)(cond & 0xF));
}
void fx_e_b(fx_emit *e, int label) {
    if (e->nfix < 256) {
        e->fix[e->nfix].pos = (int)e->len;
        e->fix[e->nfix].label = label;
        e->fix[e->nfix].cond = -1;
        e->nfix++;
    }
    fx_e_word(e, 0x14000000u);
}
void fx_e_blr(fx_emit *e, int rn) {
    fx_e_word(e, 0xD63F0000u | ((uint32_t)rn << 5));
}
void fx_e_ret(fx_emit *e) {
    fx_e_word(e, 0xD65F03C0u);
}
void fx_e_mrs_nzcv(fx_emit *e, int rt) {
    fx_e_word(e, 0xD53B4200u | (uint32_t)rt);
}
void fx_e_msr_nzcv(fx_emit *e, int rt) {
    fx_e_word(e, 0xD51B4200u | (uint32_t)rt);
}

/* x86 cc -> ARM cond. ARM C after SUBS = NOT borrow, so x86 CF=1 (borrow)
 * is ARM C=0: JB -> LO, JAE -> HS. */
int fx_arm_cond_for_cc(int cc) {
    switch (cc) {
    case FX_CC_O:  return 0x6; /* VS */
    case FX_CC_NO: return 0x7; /* VC */
    case FX_CC_B:  return 0x3; /* LO (C==0) */
    case FX_CC_AE: return 0x2; /* HS (C==1) */
    case FX_CC_E:  return 0x0; /* EQ */
    case FX_CC_NE: return 0x1; /* NE */
    case FX_CC_BE: return 0x9; /* LS */
    case FX_CC_A:  return 0x8; /* HI */
    case FX_CC_S:  return 0x4; /* MI */
    case FX_CC_NS: return 0x5; /* PL */
    case FX_CC_L:  return 0xB; /* LT */
    case FX_CC_GE: return 0xA; /* GE */
    case FX_CC_LE: return 0xD; /* LE */
    case FX_CC_G:  return 0xC; /* GT */
    default:       return 0xE; /* always (should not happen) */
    }
}
