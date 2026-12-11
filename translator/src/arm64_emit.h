/* ARM64 machine-code emitter (AArch64, little-endian).
 * Encodings follow the ARM Architecture Reference Manual; every encoding
 * used here is verified by the host-side check in tests/check_encodings.sh
 * (assemble the same instruction with aarch64 gas and compare words). */
#ifndef FX_ARM64_EMIT_H
#define FX_ARM64_EMIT_H
#include "fx86.h"

uint32_t fx_arm_reg_for_x86(int x86reg);

/* Scratch registers inside generated code (never hold a guest register). */
#define FX_SCRATCH_ADDR  11  /* guest address / membase temp */
#define FX_SCRATCH_IMM   12  /* immediate temp */
#define FX_SCRATCH_CALL  17  /* BLR target */
#define FX_CPU_REG       18  /* pointer to fx_cpu */
#define FX_XZR           31

void fx_emit_init(fx_emit *e, uint32_t *buf, size_t cap_words);
void fx_emit_resolve(fx_emit *e);
int  fx_emit_label(fx_emit *e);            /* allocate a new label id */
void fx_emit_place(fx_emit *e, int label); /* mark current position */

void fx_e_word(fx_emit *e, uint32_t w);
void fx_e_movz(fx_emit *e, int rd, uint16_t imm16, int shift); /* shift 0/16/32/48 */
void fx_e_movk(fx_emit *e, int rd, uint16_t imm16, int shift);
void fx_e_mov_imm64(fx_emit *e, int rd, uint64_t v);
void fx_e_mov_reg(fx_emit *e, int rd, int rn, int sf); /* 64- or 32-bit */
void fx_e_add_reg(fx_emit *e, int rd, int rn, int rm, int sf, int setflags);
void fx_e_sub_reg(fx_emit *e, int rd, int rn, int rm, int sf, int setflags);
void fx_e_add_shifted(fx_emit *e, int rd, int rn, int rm, int shift, int sf);
void fx_e_add_imm(fx_emit *e, int rd, int rn, uint64_t imm, int sf, int setflags);
void fx_e_sub_imm(fx_emit *e, int rd, int rn, uint64_t imm, int sf, int setflags);
void fx_e_and_reg(fx_emit *e, int rd, int rn, int rm, int sf, int setflags);
void fx_e_orr_reg(fx_emit *e, int rd, int rn, int rm, int sf);
void fx_e_eor_reg(fx_emit *e, int rd, int rn, int rm, int sf);
void fx_e_cmp_reg(fx_emit *e, int rn, int rm, int sf);
void fx_e_cmp_imm(fx_emit *e, int rn, uint64_t imm, int sf);
void fx_e_tst_reg(fx_emit *e, int rn, int rm, int sf);
void fx_e_sxtw(fx_emit *e, int rd, int rn);   /* sign-extend W -> X */
void fx_e_ubfm(fx_emit *e, int rd, int rn, int immr, int imms, int sf);
void fx_e_mul_reg(fx_emit *e, int rd, int rn, int rm, int sf);
void fx_e_ldrb_off(fx_emit *e, int rt, int rn, int64_t off);
void fx_e_ldrh_off(fx_emit *e, int rt, int rn, int64_t off);
void fx_e_shift_imm(fx_emit *e, int kind, int rd, int rn, int amount, int sf);
void fx_e_shift_reg(fx_emit *e, int kind, int rd, int rn, int rm, int sf);
/* kind for shifts: 0 = LSL, 1 = LSR, 2 = ASR */
void fx_e_ldr_off(fx_emit *e, int rt, int rn, int64_t off, int sf);
void fx_e_str_off(fx_emit *e, int rt, int rn, int64_t off, int sf);
void fx_e_ldr_reg(fx_emit *e, int rt, int rn, int rm, int sf);
void fx_e_str_reg(fx_emit *e, int rt, int rn, int rm, int sf);
void fx_e_str_pre(fx_emit *e, int rt, int rn, int imm9); /* [rn, #imm]! */
void fx_e_ldr_post(fx_emit *e, int rt, int rn, int imm9); /* [rn], #imm */
void fx_e_b_cond(fx_emit *e, int cond, int label);
void fx_e_b(fx_emit *e, int label);
void fx_e_blr(fx_emit *e, int rn);
void fx_e_ret(fx_emit *e);
void fx_e_mrs_nzcv(fx_emit *e, int rt);
void fx_e_msr_nzcv(fx_emit *e, int rt);

/* Map an x86 condition code to an ARM condition code. */
int fx_arm_cond_for_cc(int cc);

#endif
