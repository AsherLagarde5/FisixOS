/* check_encodings.c: emit one of each ARM64 instruction the translator
 * uses, print the words; compare_encodings.py diffs them against the
 * same instructions assembled by aarch64 gas (ref_enc.s). */
#include <stdio.h>
#include <stdint.h>
#include "../src/arm64_emit.h"

static uint32_t buf[512];
static fx_emit e;

static void dump(const char *tag) {
    for (size_t i = 0; i < e.len; i++) printf("WORD %08x\n", buf[i]);
    printf("END %s %zu\n", tag, e.len);
    e.len = 0;
}

int main(void) {
    fx_emit_init(&e, buf, 512);
    fx_e_movz(&e, 0, 0x1234, 0);
    fx_e_movk(&e, 0, 0x5678, 16);
    fx_e_mov_imm64(&e, 1, 0x1122334455667788ULL);
    fx_e_mov_reg(&e, 2, 3, 1);
    fx_e_mov_reg(&e, 2, 3, 0);
    fx_e_add_reg(&e, 0, 1, 2, 1, 0);
    fx_e_add_reg(&e, 0, 1, 2, 1, 1);
    fx_e_add_reg(&e, 0, 1, 2, 0, 0);
    fx_e_sub_reg(&e, 0, 1, 2, 1, 0);
    fx_e_sub_reg(&e, 0, 1, 2, 1, 1);
    fx_e_add_shifted(&e, 0, 1, 2, 3, 1);
    fx_e_add_imm(&e, 0, 1, 100, 1, 0);
    fx_e_add_imm(&e, 0, 1, 100, 1, 1);
    fx_e_add_imm(&e, 0, 1, 100, 0, 0);
    fx_e_sub_imm(&e, 0, 1, 100, 1, 0);
    fx_e_sub_imm(&e, 0, 1, 100, 1, 1);
    fx_e_and_reg(&e, 0, 1, 2, 1, 0);
    fx_e_and_reg(&e, 0, 1, 2, 1, 1);
    fx_e_orr_reg(&e, 0, 1, 2, 1);
    fx_e_orr_reg(&e, 0, 1, 2, 0);
    fx_e_eor_reg(&e, 0, 1, 2, 1);
    fx_e_cmp_reg(&e, 1, 2, 1);
    fx_e_cmp_reg(&e, 1, 2, 0);
    fx_e_cmp_imm(&e, 1, 7, 1);
    fx_e_tst_reg(&e, 1, 2, 1);
    fx_e_sxtw(&e, 0, 1);
    fx_e_shift_imm(&e, 0, 0, 1, 4, 1);
    fx_e_shift_imm(&e, 1, 0, 1, 4, 1);
    fx_e_shift_imm(&e, 2, 0, 1, 4, 1);
    fx_e_shift_imm(&e, 0, 0, 1, 4, 0);
    fx_e_shift_reg(&e, 0, 0, 1, 2, 1);
    fx_e_shift_reg(&e, 1, 0, 1, 2, 1);
    fx_e_shift_reg(&e, 2, 0, 1, 2, 1);
    fx_e_ldr_off(&e, 0, 1, 16, 1);
    fx_e_str_off(&e, 0, 1, 16, 1);
    fx_e_ldr_off(&e, 0, 1, 16, 0);
    fx_e_str_off(&e, 0, 1, 16, 0);
    fx_e_ldr_reg(&e, 0, 1, 2, 1);
    fx_e_str_reg(&e, 0, 1, 2, 1);
    fx_e_ldr_reg(&e, 0, 1, 2, 0);
    fx_e_str_reg(&e, 0, 1, 2, 0);
    fx_e_str_pre(&e, 0, 1, -8);
    fx_e_ldr_post(&e, 0, 1, 8);
    fx_e_mrs_nzcv(&e, 0);
    fx_e_msr_nzcv(&e, 0);
    fx_e_blr(&e, 1);
    fx_e_ret(&e);
    fx_e_mul_reg(&e, 0, 1, 2, 1);
    fx_e_mul_reg(&e, 0, 1, 2, 0);
    fx_e_ubfm(&e, 0, 1, 0, 7, 1);
    fx_e_ubfm(&e, 0, 1, 0, 15, 1);
    fx_e_ldrb_off(&e, 0, 1, 16);
    fx_e_ldrh_off(&e, 0, 1, 16);
    fx_e_ldrb_off(&e, 0, 1, 0);
    fx_e_ldrh_off(&e, 0, 1, 0);
    dump("main");
    /* Branch test: b.eq over one instruction to a label. */
    fx_emit_init(&e, buf, 512);
    int lab = fx_emit_label(&e);
    fx_e_b_cond(&e, 0, lab);
    fx_e_mov_reg(&e, 0, 0, 1);
    fx_emit_place(&e, lab);
    fx_e_ret(&e);
    fx_emit_resolve(&e);
    dump("branch");
    return 0;
}
