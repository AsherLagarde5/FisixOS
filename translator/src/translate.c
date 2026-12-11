/* fx86 block translator: x86_64 basic block -> native AArch64 code.
 *
 * Generated-block ABI (see also trampoline.S):
 *   entry: x0 = fx_cpu*, x18 is set to x0 inside the block.
 *   Guest registers live in AArch64 registers for the whole block
 *   (fx_arm_reg_for_x86); ARM NZCV carries the x86 flags, restored
 *   from cpu->nzcv in the prologue (MSR) and saved back in every
 *   epilogue (MRS). A block returns the next guest RIP in x0.
 *   The trampoline saves/restores all host callee-saved registers,
 *   so the block may clobber x19-x28/x29 freely.
 *
 * Invariants the emitter relies on:
 *   - MOV / LDR / STR / address arithmetic never set flags, so NZCV
 *     survives from the flag-setting instruction to a later Jcc.
 *   - ADD/SUB/CMP use ADDS/SUBS; AND uses ANDS; OR/XOR use ORR/EOR
 *     followed by TST (ORR/EOR have no flag-setting form).
 *   - INC/DEC use ADDS/SUBS #1 and therefore clobber CF (x86 INC/DEC
 *     preserve CF). A Jcc on CF after INC/DEC in the same block reads
 *     the wrong carry; documented in README, interpreter is exact.
 *   - Shifts set N/Z (via TST) but C/V are approximate in translated
 *     code; the interpreter computes shift flags exactly.
 *   - IMUL likewise sets N/Z via TST and clears C/V in translated code
 *     (correct when the product fits; the interpreter sets CF/OF exactly).
 *   - MOVZX never sets flags on either path (UBFM / LDRB / LDRH don't).
 *   - Paging (Stage 2): when the guest has paging on, every memory
 *     access in a translated block goes through fx_translate_host
 *     (a C helper call). The helper call may clobber the caller-saved
 *     guest registers (R10/R11/R12/R13/R15) and NZCV, so they are
 *     saved to cpu->regs and restored around each call. Paged mode is
 *     correct but slow; a TLB fast path is future work. A CR write
 *     ends the block (it can change the VA->PA mapping).
 */
#include "fx86.h"
#include "arm64_emit.h"
#include <stdlib.h>

#define BLOCK_MAX_INSNS 48
#define BLOCK_CODE_WORDS 1024

static void emit_prologue(fx_emit *e) {
    fx_e_mov_reg(e, FX_CPU_REG, 0, 1); /* mov x18, x0 */
    /* Load all guest registers from cpu->regs[]. */
    for (int r = 0; r < 16; r++) {
        int arm = (int)fx_arm_reg_for_x86(r);
        fx_e_ldr_off(e, arm, FX_CPU_REG, FX_OFF_REGS + r * 8, 1);
    }
    /* Restore flags into NZCV. */
    fx_e_ldr_off(e, FX_SCRATCH_IMM, FX_CPU_REG, FX_OFF_NZCV, 1);
    fx_e_msr_nzcv(e, FX_SCRATCH_IMM);
}

static void emit_store_all(fx_emit *e) {
    for (int r = 0; r < 16; r++) {
        int arm = (int)fx_arm_reg_for_x86(r);
        fx_e_str_off(e, arm, FX_CPU_REG, FX_OFF_REGS + r * 8, 1);
    }
    fx_e_mrs_nzcv(e, FX_SCRATCH_IMM);
    fx_e_str_off(e, FX_SCRATCH_IMM, FX_CPU_REG, FX_OFF_NZCV, 1);
}

/* ---- paged memory access (Stage 2) -------------------------------------- */
/* Forward declarations: the paged helpers below are defined before the
 * direct-path emitters they call into. */
static void emit_epilogue_imm(fx_emit *e, uint64_t rip);
static int emit_addr(fx_emit *e, uint64_t pc_after, const fx_operand *o,
                     int64_t *off_out);
/* Set by fx_translate at the start of each block: whether the guest has
 * paging on while this block runs. All memory accesses in the block use
 * the same mode (a CR write ends the block, so the mode cannot change
 * mid-block). */
static int paging_on;

/* Restore the caller-saved guest registers and NZCV saved by
 * emit_translate_call (from cpu->regs). */
static void emit_restore_saved(fx_emit *e) {
    fx_e_ldr_off(e, 9, FX_CPU_REG, FX_OFF_NZCV, 1);
    fx_e_msr_nzcv(e, 9);
    fx_e_ldr_off(e, 9, FX_CPU_REG, FX_OFF_REGS + 10 * 8, 1);  /* R10 */
    fx_e_ldr_off(e, 10, FX_CPU_REG, FX_OFF_REGS + 11 * 8, 1); /* R11 */
    fx_e_ldr_off(e, 13, FX_CPU_REG, FX_OFF_REGS + 12 * 8, 1); /* R12 */
    fx_e_ldr_off(e, 14, FX_CPU_REG, FX_OFF_REGS + 13 * 8, 1); /* R13 */
    fx_e_ldr_off(e, 15, FX_CPU_REG, FX_OFF_REGS + 15 * 8, 1); /* R15 */
}

/* Call fx_translate_host(cpu, va_in_x11, is_write) and leave the host
 * pointer in x0 (0 on fault). The VA must already be in x11
 * (FX_SCRATCH_ADDR). Saves the caller-saved guest registers
 * (x9/x10/x13/x14/x15 = R10/R11/R12/R13/R15), NZCV, LR and x12 around
 * the C call, because a C call may clobber them. On fault, branches
 * to `fault_label` (the helper set fault_pending; fx_run delivers
 * the #PF). On the not-faulted path the saved regs + NZCV are
 * restored here, before the caller uses x0. */
static void emit_translate_call(fx_emit *e, int is_write, int fault_label) {
    fx_e_str_off(e, 9, FX_CPU_REG, FX_OFF_REGS + 10 * 8, 1);
    fx_e_str_off(e, 10, FX_CPU_REG, FX_OFF_REGS + 11 * 8, 1);
    fx_e_str_off(e, 13, FX_CPU_REG, FX_OFF_REGS + 12 * 8, 1);
    fx_e_str_off(e, 14, FX_CPU_REG, FX_OFF_REGS + 13 * 8, 1);
    fx_e_str_off(e, 15, FX_CPU_REG, FX_OFF_REGS + 15 * 8, 1);
    fx_e_mrs_nzcv(e, 9);
    fx_e_str_off(e, 9, FX_CPU_REG, FX_OFF_NZCV, 1);
    fx_e_str_pre(e, 30, 31, -16); /* push LR */
    fx_e_str_pre(e, 12, 31, -16); /* push x12 (a store value may live there) */
    fx_e_mov_reg(e, 0, FX_CPU_REG, 1);
    fx_e_mov_reg(e, 1, FX_SCRATCH_ADDR, 1);
    fx_e_mov_imm64(e, 2, (uint64_t)is_write);
    fx_e_mov_imm64(e, FX_SCRATCH_CALL, (uint64_t)(uintptr_t)fx_translate_host);
    fx_e_blr(e, FX_SCRATCH_CALL);
    fx_e_ldr_post(e, 12, 31, 16);
    fx_e_ldr_post(e, 30, 31, 16);
    fx_e_cmp_imm(e, 0, 0, 1);
    fx_e_b_cond(e, 0, fault_label); /* B.EQ fault */
    emit_restore_saved(e);
}

/* Full guest VA of a memory operand into x11. */
static void emit_addr_to_x11(fx_emit *e, uint64_t pc_after,
                             const fx_operand *o) {
    int64_t off = 0;
    int addr = emit_addr(e, pc_after, o, &off);
    if (addr != FX_SCRATCH_ADDR) fx_e_mov_reg(e, FX_SCRATCH_ADDR, addr, 1);
    if (off) fx_e_add_imm(e, FX_SCRATCH_ADDR, FX_SCRATCH_ADDR,
                          (uint64_t)off, 1, 0);
}

/* Paged variants of the three memory accessors: translate the VA, then
 * load/store through the returned host pointer. On a fault the block
 * ends with an epilogue returning `pc` (the FAULTING instruction, not
 * pc_after) so fx_run can deliver the #PF for it and the handler's
 * IRET re-executes it. */
static void emit_load_mem_paged(fx_emit *e, uint64_t pc, uint64_t pc_after,
                                const fx_operand *o, int size, int dst_arm) {
    int fault = fx_emit_label(e);
    int done = fx_emit_label(e);
    emit_addr_to_x11(e, pc_after, o);
    emit_translate_call(e, 0, fault);
    fx_e_ldr_off(e, dst_arm, 0, 0, size == 8 ? 1 : 0);
    fx_e_b(e, done);
    fx_emit_place(e, fault);
    emit_restore_saved(e);
    emit_epilogue_imm(e, pc);
    fx_emit_place(e, done);
}

static void emit_load_mem_zx_paged(fx_emit *e, uint64_t pc, uint64_t pc_after,
                                   const fx_operand *o, int width, int dst_arm) {
    int fault = fx_emit_label(e);
    int done = fx_emit_label(e);
    emit_addr_to_x11(e, pc_after, o);
    emit_translate_call(e, 0, fault);
    if (width == 1) fx_e_ldrb_off(e, dst_arm, 0, 0);
    else fx_e_ldrh_off(e, dst_arm, 0, 0);
    fx_e_b(e, done);
    fx_emit_place(e, fault);
    emit_restore_saved(e);
    emit_epilogue_imm(e, pc);
    fx_emit_place(e, done);
}

static void emit_store_mem_paged(fx_emit *e, uint64_t pc, uint64_t pc_after,
                                 const fx_operand *o, int size, int src_arm) {
    int fault = fx_emit_label(e);
    int done = fx_emit_label(e);
    emit_addr_to_x11(e, pc_after, o);
    emit_translate_call(e, 1, fault);
    fx_e_str_off(e, src_arm, 0, 0, size == 8 ? 1 : 0);
    fx_e_b(e, done);
    fx_emit_place(e, fault);
    emit_restore_saved(e);
    emit_epilogue_imm(e, pc);
    fx_emit_place(e, done);
}

/* Push an 8-byte value (already in src_arm) onto the guest stack,
 * translating RSP when paging is on. RSP is decremented first. */
static void emit_push_paged(fx_emit *e, uint64_t pc, uint64_t pc_after, int src_arm) {
    int rsp = (int)fx_arm_reg_for_x86(FX_RSP);
    int fault = fx_emit_label(e);
    int done = fx_emit_label(e);
    fx_e_sub_imm(e, rsp, rsp, 8, 1, 0);
    fx_e_mov_reg(e, FX_SCRATCH_ADDR, rsp, 1);
    emit_translate_call(e, 1, fault);
    fx_e_str_off(e, src_arm, 0, 0, 1);
    fx_e_b(e, done);
    fx_emit_place(e, fault);
    emit_restore_saved(e);
    emit_epilogue_imm(e, pc);
    fx_emit_place(e, done);
}

/* Pop an 8-byte value from the guest stack into dst_arm, translating
 * RSP when paging is on. RSP is incremented after the load. */
static void emit_pop_paged(fx_emit *e, uint64_t pc, uint64_t pc_after, int dst_arm) {
    int rsp = (int)fx_arm_reg_for_x86(FX_RSP);
    int fault = fx_emit_label(e);
    int done = fx_emit_label(e);
    fx_e_mov_reg(e, FX_SCRATCH_ADDR, rsp, 1);
    emit_translate_call(e, 0, fault);
    fx_e_ldr_off(e, dst_arm, 0, 0, 1);
    fx_e_add_imm(e, rsp, rsp, 8, 1, 0);
    fx_e_b(e, done);
    fx_emit_place(e, fault);
    emit_restore_saved(e);
    emit_epilogue_imm(e, pc);
    fx_emit_place(e, done);
}

/* Epilogue: store regs + flags, return `rip` (immediate) in x0. */
static void emit_epilogue_imm(fx_emit *e, uint64_t rip) {
    emit_store_all(e);
    fx_e_mov_imm64(e, 0, rip);
    fx_e_ret(e);
}
/* Epilogue: x0 already holds the next RIP (in `src` ARM reg). */
static void emit_epilogue_reg(fx_emit *e, int src_arm) {
    if (src_arm != 0) fx_e_mov_reg(e, 0, src_arm, 1);
    emit_store_all(e);
    fx_e_ret(e);
}

/* Compute the guest address of a memory operand into a register.
 * Returns the ARM register holding the address; *off_out is an extra
 * unsigned byte offset usable directly in LDR/STR (0 when none).
 * Only called for OP_MEM operands. `pc_after` is the address of the
 * next x86 instruction (for RIP-relative operands). */
static int emit_addr(fx_emit *e, uint64_t pc_after, const fx_operand *o,
                     int64_t *off_out) {
    *off_out = 0;
    if (o->rip_rel) {
        fx_e_mov_imm64(e, FX_SCRATCH_ADDR, pc_after + (uint64_t)o->disp);
        return FX_SCRATCH_ADDR;
    }
    if (o->base < 0 && o->index < 0) {
        fx_e_mov_imm64(e, FX_SCRATCH_ADDR, (uint64_t)o->disp);
        return FX_SCRATCH_ADDR;
    }
    int base_arm = -1;
    if (o->base >= 0) base_arm = (int)fx_arm_reg_for_x86(o->base);
    if (o->index >= 0) {
        int idx_arm = (int)fx_arm_reg_for_x86(o->index);
        int log2scale = 0;
        while ((1 << log2scale) < o->scale) log2scale++;
        if (base_arm >= 0) {
            fx_e_mov_reg(e, FX_SCRATCH_ADDR, base_arm, 1);
            fx_e_add_shifted(e, FX_SCRATCH_ADDR, FX_SCRATCH_ADDR, idx_arm,
                             log2scale, 1);
        } else {
            fx_e_mov_imm64(e, FX_SCRATCH_ADDR, 0);
            fx_e_add_shifted(e, FX_SCRATCH_ADDR, FX_SCRATCH_ADDR, idx_arm,
                             log2scale, 1);
        }
        if (o->disp) {
            if (o->disp > 0) fx_e_add_imm(e, FX_SCRATCH_ADDR, FX_SCRATCH_ADDR,
                                          (uint64_t)o->disp, 1, 0);
            else fx_e_sub_imm(e, FX_SCRATCH_ADDR, FX_SCRATCH_ADDR,
                              (uint64_t)(-o->disp), 1, 0);
        }
        return FX_SCRATCH_ADDR;
    }
    /* base only */
    if (o->disp == 0) return base_arm;
    if (o->disp > 0 && o->disp <= 16376) {
        /* LDR/STR unsigned offset: 64-bit steps of 8, 32-bit steps of 4.
         * Only use this path when disp is a multiple of 8 (safe for
         * both sizes) and fits the smaller 32-bit range. */
        if ((o->disp % 8) == 0) { *off_out = o->disp; return base_arm; }
    }
    fx_e_mov_reg(e, FX_SCRATCH_ADDR, base_arm, 1);
    if (o->disp > 0) fx_e_add_imm(e, FX_SCRATCH_ADDR, FX_SCRATCH_ADDR,
                                  (uint64_t)o->disp, 1, 0);
    else fx_e_sub_imm(e, FX_SCRATCH_ADDR, FX_SCRATCH_ADDR,
                      (uint64_t)(-o->disp), 1, 0);
    return FX_SCRATCH_ADDR;
}

/* Load a guest memory address's contents. `size` is 4 or 8.
 * Uses x16 as the membase temp so FX_SCRATCH_IMM (x12) stays free
 * for an ALU destination held across a source load. */
static void emit_load_mem(fx_emit *e, uint64_t pc, uint64_t pc_after,
                          const fx_operand *o, int size, int dst_arm) {
    if (paging_on) {
        emit_load_mem_paged(e, pc, pc_after, o, size, dst_arm);
        return;
    }
    int64_t off = 0;
    int addr = emit_addr(e, pc_after, o, &off);
    /* membase: guest addresses are offsets into cpu->mem. */
    fx_e_ldr_off(e, 16, FX_CPU_REG, FX_OFF_MEM, 1);
    /* host_ptr = membase + guest_addr */
    fx_e_add_reg(e, FX_SCRATCH_ADDR, 16, addr, 1, 0);
    /* NOTE: addr may BE FX_SCRATCH_ADDR; the ADD above already used it
     * as a source, so overwriting it here is fine. */
    fx_e_ldr_off(e, dst_arm, FX_SCRATCH_ADDR, off, size == 8 ? 1 : 0);
}

/* Load a byte/halfword from guest memory, zero-extended (MOVZX source).
 * `width` is 1 or 2. Destination is a W register (LDRB/LDRH), which
 * zero-extends into the X register automatically. */
static void emit_load_mem_zx(fx_emit *e, uint64_t pc, uint64_t pc_after,
                             const fx_operand *o, int width, int dst_arm) {
    if (paging_on) {
        emit_load_mem_zx_paged(e, pc, pc_after, o, width, dst_arm);
        return;
    }
    int64_t off = 0;
    int addr = emit_addr(e, pc_after, o, &off);
    fx_e_ldr_off(e, 16, FX_CPU_REG, FX_OFF_MEM, 1);
    fx_e_add_reg(e, FX_SCRATCH_ADDR, 16, addr, 1, 0);
    /* LDRB/LDRH unsigned offset only reaches 4095 / 8190 bytes; a big
     * displacement from emit_addr is folded into the pointer instead. */
    int64_t max_off = (width == 1) ? 4095 : 8190;
    if (off < 0 || off > max_off || (width == 2 && (off & 1))) {
        if (off) fx_e_add_imm(e, FX_SCRATCH_ADDR, FX_SCRATCH_ADDR,
                              (uint64_t)off, 1, 0);
        off = 0;
    }
    if (width == 1) fx_e_ldrb_off(e, dst_arm, FX_SCRATCH_ADDR, off);
    else fx_e_ldrh_off(e, dst_arm, FX_SCRATCH_ADDR, off);
}

static void emit_store_mem(fx_emit *e, uint64_t pc, uint64_t pc_after,
                           const fx_operand *o, int size, int src_arm) {
    if (paging_on) {
        emit_store_mem_paged(e, pc, pc_after, o, size, src_arm);
        return;
    }
    int64_t off = 0;
    int addr = emit_addr(e, pc_after, o, &off);
    /* addr is in `addr` (maybe FX_SCRATCH_ADDR); membase goes to x16. */
    fx_e_ldr_off(e, 16, FX_CPU_REG, FX_OFF_MEM, 1);
    fx_e_add_reg(e, 16, 16, addr, 1, 0);
    fx_e_str_off(e, src_arm, 16, off, size == 8 ? 1 : 0);
}

/* Load an operand's value into `dst_arm` (used for ALU sources). */
static void emit_load_operand(fx_emit *e, uint64_t pc, uint64_t pc_after,
                              const fx_operand *o, int size, int dst_arm) {
    if (o->kind == FX_OP_REG) {
        int s = (int)fx_arm_reg_for_x86(o->reg);
        if (s != dst_arm) fx_e_mov_reg(e, dst_arm, s, size == 8 ? 1 : 0);
        return;
    }
    if (o->kind == FX_OP_MEM) {
        emit_load_mem(e, pc, pc_after, o, size, dst_arm);
        return;
    }
    /* immediate */
    fx_e_mov_imm64(e, dst_arm, o->imm);
}

/* Translate one non-control-flow instruction. Returns 0 if the
 * instruction cannot be translated (caller ends the block before it). */
static int emit_insn(fx_emit *e, fx_cpu *cpu, const fx_insn *in,
                     uint64_t pc, uint64_t pc_after) {
    int sf = (in->size == 8) ? 1 : 0;
    (void)cpu;
    switch (in->kind) {
    case FX_I_MOV: {
        if (in->dst.kind == FX_OP_REG && in->src.kind == FX_OP_REG) {
            int d = (int)fx_arm_reg_for_x86(in->dst.reg);
            int s = (int)fx_arm_reg_for_x86(in->src.reg);
            if (d != s) fx_e_mov_reg(e, d, s, sf);
            return 1;
        }
        if (in->dst.kind == FX_OP_REG && in->src.kind == FX_OP_MEM) {
            int d = (int)fx_arm_reg_for_x86(in->dst.reg);
            emit_load_mem(e, pc, pc_after, &in->src, in->size, d);
            return 1;
        }
        if (in->dst.kind == FX_OP_MEM && in->src.kind == FX_OP_REG) {
            int s = (int)fx_arm_reg_for_x86(in->src.reg);
            emit_store_mem(e, pc, pc_after, &in->dst, in->size, s);
            return 1;
        }
        if (in->dst.kind == FX_OP_REG && in->src.kind == FX_OP_IMM) {
            int d = (int)fx_arm_reg_for_x86(in->dst.reg);
            fx_e_mov_imm64(e, d, in->src.imm);
            return 1;
        }
        if (in->dst.kind == FX_OP_MEM && in->src.kind == FX_OP_IMM) {
            fx_e_mov_imm64(e, FX_SCRATCH_IMM, in->src.imm);
            emit_store_mem(e, pc, pc_after, &in->dst, in->size, FX_SCRATCH_IMM);
            return 1;
        }
        return 0; }
    case FX_I_MOVSXD: {
        int d = (int)fx_arm_reg_for_x86(in->dst.reg);
        if (in->src.kind == FX_OP_REG) {
            int s = (int)fx_arm_reg_for_x86(in->src.reg);
            fx_e_sxtw(e, d, s);
            return 1;
        }
        if (in->src.kind == FX_OP_MEM) {
            emit_load_mem(e, pc, pc_after, &in->src, 4, FX_SCRATCH_IMM);
            fx_e_sxtw(e, d, FX_SCRATCH_IMM);
            return 1;
        }
        return 0; }
    case FX_I_MOVZX: {
        int d = (int)fx_arm_reg_for_x86(in->dst.reg);
        int imms = (in->src_size == 1) ? 7 : 15; /* UBFM width-1 */
        if (in->src.kind == FX_OP_REG) {
            int s = (int)fx_arm_reg_for_x86(in->src.reg);
            fx_e_ubfm(e, d, s, 0, imms, 1);
            return 1;
        }
        if (in->src.kind == FX_OP_MEM) {
            emit_load_mem_zx(e, pc, pc_after, &in->src, in->src_size, d);
            return 1;
        }
        return 0; }
    case FX_I_IMUL: {
        int d = (int)fx_arm_reg_for_x86(in->dst.reg);
        /* src into x16 first: dst may be the same register as src. */
        if (in->has_imm) {
            emit_load_operand(e, pc, pc_after, &in->src, in->size, 16);
            fx_e_mov_imm64(e, FX_SCRATCH_IMM, in->imm);
            fx_e_mul_reg(e, d, 16, FX_SCRATCH_IMM, sf);
        } else {
            emit_load_operand(e, pc, pc_after, &in->src, in->size, 16);
            fx_e_mul_reg(e, d, d, 16, sf);
        }
        /* Flags are approximate in translated code (like shifts):
         * N/Z from the result, C/V cleared. x86 sets CF/OF only on
         * overflow; the interpreter computes them exactly. */
        fx_e_tst_reg(e, d, d, sf);
        return 1; }
    case FX_I_LEA: {
        int d = (int)fx_arm_reg_for_x86(in->dst.reg);
        const fx_operand *o = &in->src;
        if (o->rip_rel) {
            fx_e_mov_imm64(e, d, pc_after + (uint64_t)o->disp);
            return 1;
        }
        if (o->base < 0 && o->index < 0) {
            fx_e_mov_imm64(e, d, (uint64_t)o->disp);
            return 1;
        }
        if (o->index >= 0) {
            int idx = (int)fx_arm_reg_for_x86(o->index);
            int log2scale = 0;
            while ((1 << log2scale) < o->scale) log2scale++;
            if (o->base >= 0) {
                int b = (int)fx_arm_reg_for_x86(o->base);
                fx_e_mov_reg(e, d, b, 1);
            } else {
                fx_e_mov_imm64(e, d, 0);
            }
            fx_e_add_shifted(e, d, d, idx, log2scale, 1);
            if (o->disp > 0) fx_e_add_imm(e, d, d, (uint64_t)o->disp, 1, 0);
            else if (o->disp < 0) fx_e_sub_imm(e, d, d, (uint64_t)(-o->disp), 1, 0);
            return 1;
        }
        int b = (int)fx_arm_reg_for_x86(o->base);
        if (d != b) fx_e_mov_reg(e, d, b, 1);
        if (o->disp > 0) fx_e_add_imm(e, d, d, (uint64_t)o->disp, 1, 0);
        else if (o->disp < 0) fx_e_sub_imm(e, d, d, (uint64_t)(-o->disp), 1, 0);
        return 1; }
    case FX_I_ADD: case FX_I_SUB: case FX_I_CMP:
    case FX_I_AND: case FX_I_OR: case FX_I_XOR: case FX_I_TEST: {
        int is_cmp = (in->kind == FX_I_CMP || in->kind == FX_I_TEST);
        int dst_is_mem = (in->dst.kind == FX_OP_MEM);
        int dreg;
        if (dst_is_mem) {
            /* load dst into scratch, operate, store back (unless CMP/TEST) */
            emit_load_mem(e, pc, pc_after, &in->dst, in->size, FX_SCRATCH_IMM);
            dreg = FX_SCRATCH_IMM;
        } else if (in->dst.kind == FX_OP_REG) {
            dreg = (int)fx_arm_reg_for_x86(in->dst.reg);
        } else return 0;
        /* source into x16 (kept separate from dreg scratch) */
        int sreg = 16;
        int use_imm_form = 0;
        if (in->src.kind == FX_OP_IMM &&
            (in->kind == FX_I_ADD || in->kind == FX_I_SUB ||
             in->kind == FX_I_CMP)) {
            /* ADD/SUB/CMP have immediate forms; AND/OR/XOR/TEST do not
             * (no bitmask-imm emitter in v1), so they load the imm. */
            uint64_t imm = in->src.imm;
            if (imm < 4096 || (imm % 4096 == 0 && imm / 4096 < 4096))
                use_imm_form = 1;
        }
        if (use_imm_form) {
            if (in->kind == FX_I_ADD) fx_e_add_imm(e, dreg, dreg, in->src.imm, sf, 1);
            else if (in->kind == FX_I_SUB) fx_e_sub_imm(e, dreg, dreg, in->src.imm, sf, 1);
            else fx_e_cmp_imm(e, dreg, in->src.imm, sf);
        } else {
            emit_load_operand(e, pc, pc_after, &in->src, in->size, sreg);
            if (in->kind == FX_I_ADD) fx_e_add_reg(e, dreg, dreg, sreg, sf, 1);
            else if (in->kind == FX_I_SUB) fx_e_sub_reg(e, dreg, dreg, sreg, sf, 1);
            else if (in->kind == FX_I_CMP) fx_e_cmp_reg(e, dreg, sreg, sf);
            else if (in->kind == FX_I_AND) fx_e_and_reg(e, dreg, dreg, sreg, sf, 1);
            else if (in->kind == FX_I_OR) {
                fx_e_orr_reg(e, dreg, dreg, sreg, sf);
                fx_e_tst_reg(e, dreg, dreg, sf);
            } else if (in->kind == FX_I_XOR) {
                fx_e_eor_reg(e, dreg, dreg, sreg, sf);
                fx_e_tst_reg(e, dreg, dreg, sf);
            } else { /* TEST */
                fx_e_tst_reg(e, dreg, sreg, sf);
            }
        }
        if (dst_is_mem && !is_cmp)
            emit_store_mem(e, pc, pc_after, &in->dst, in->size, dreg);
        return 1; }
    case FX_I_INC: case FX_I_DEC: {
        int is_inc = (in->kind == FX_I_INC);
        if (in->dst.kind == FX_OP_REG) {
            int d = (int)fx_arm_reg_for_x86(in->dst.reg);
            if (is_inc) fx_e_add_imm(e, d, d, 1, sf, 1);
            else fx_e_sub_imm(e, d, d, 1, sf, 1);
            return 1;
        }
        if (in->dst.kind == FX_OP_MEM) {
            emit_load_mem(e, pc, pc_after, &in->dst, in->size, FX_SCRATCH_IMM);
            if (is_inc) fx_e_add_imm(e, FX_SCRATCH_IMM, FX_SCRATCH_IMM, 1, sf, 1);
            else fx_e_sub_imm(e, FX_SCRATCH_IMM, FX_SCRATCH_IMM, 1, sf, 1);
            emit_store_mem(e, pc, pc_after, &in->dst, in->size, FX_SCRATCH_IMM);
            return 1;
        }
        return 0; }
    case FX_I_SHL: case FX_I_SHR: case FX_I_SAR: {
        if (in->dst.kind != FX_OP_REG) return 0; /* mem shifts: interp */
        int d = (int)fx_arm_reg_for_x86(in->dst.reg);
        int skind = (in->kind == FX_I_SHL) ? 0 : (in->kind == FX_I_SHR) ? 1 : 2;
        if (in->src.kind == FX_OP_IMM) {
            fx_e_shift_imm(e, skind, d, d, (int)in->src.imm, sf);
        } else {
            /* shift by CL: count in RCX (ARM x20), low byte */
            fx_e_shift_reg(e, skind, d, d, (int)fx_arm_reg_for_x86(FX_RCX), sf);
        }
        /* Approximate flags: N/Z from the result, C/V cleared. */
        fx_e_tst_reg(e, d, d, sf);
        return 1; }
    case FX_I_PUSH: {
        int rsp = (int)fx_arm_reg_for_x86(FX_RSP);
        /* Guest stack lives in guest RAM: host address = membase + RSP. */
        if (in->dst.kind == FX_OP_REG) {
            int s = (int)fx_arm_reg_for_x86(in->dst.reg);
            if (paging_on) { emit_push_paged(e, pc, pc_after, s); return 1; }
            fx_e_sub_imm(e, rsp, rsp, 8, 1, 0);
            fx_e_ldr_off(e, 16, FX_CPU_REG, FX_OFF_MEM, 1);
            fx_e_add_reg(e, 16, 16, rsp, 1, 0);
            fx_e_str_off(e, s, 16, 0, 1);
            return 1;
        }
        if (in->dst.kind == FX_OP_IMM) {
            fx_e_mov_imm64(e, FX_SCRATCH_IMM, in->dst.imm);
            if (paging_on) { emit_push_paged(e, pc, pc_after, FX_SCRATCH_IMM); return 1; }
            fx_e_sub_imm(e, rsp, rsp, 8, 1, 0);
            fx_e_ldr_off(e, 16, FX_CPU_REG, FX_OFF_MEM, 1);
            fx_e_add_reg(e, 16, 16, rsp, 1, 0);
            fx_e_str_off(e, FX_SCRATCH_IMM, 16, 0, 1);
            return 1;
        }
        return 0; }
    case FX_I_POP: {
        int rsp = (int)fx_arm_reg_for_x86(FX_RSP);
        if (in->dst.kind == FX_OP_REG) {
            int d = (int)fx_arm_reg_for_x86(in->dst.reg);
            if (paging_on) { emit_pop_paged(e, pc, pc_after, d); return 1; }
            fx_e_ldr_off(e, 16, FX_CPU_REG, FX_OFF_MEM, 1);
            fx_e_add_reg(e, 16, 16, rsp, 1, 0);
            fx_e_ldr_off(e, d, 16, 0, 1);
            fx_e_add_imm(e, rsp, rsp, 8, 1, 0);
            return 1;
        }
        return 0; }
    default:
        return 0;
    }
    (void)pc;
}

/* Is this a block-terminating (control-flow) instruction? */
static int is_control(const fx_insn *in) {
    switch (in->kind) {
    case FX_I_JMP: case FX_I_JCC: case FX_I_CALL: case FX_I_RET:
    case FX_I_HLT: case FX_I_SYSCALL:
    case FX_I_MOV_CR_TO: case FX_I_MOV_CR_FROM:
        /* A CR write can change paging / CR3, so it ends the block. */
        return 1;
    case FX_I_STI: case FX_I_CLI: case FX_I_INT: case FX_I_IRET:
        /* Interrupt ops go through a host call (IDT / RFLAGS), so
         * they end the block like SYSCALL does. */
        return 1;
    default:
        return 0;
    }
}

/* Emit a block-ending host call: store regs, set RIP=pc_after, call
 * fn(cpu, a1, a2, a3), reload RIP, return. a1 and a3 are immediates;
 * a2 is either a guest register (a2_reg >= 0, its ARM value goes in
 * x2, 32-bit form when a2_sf == 0) or an immediate (a2_imm). Used for
 * the MOV CR ops, which must end the block: they can change paging /
 * CR3, so later instructions must be translated fresh. */
static void emit_host_call2(fx_emit *e, uint64_t pc_after, void *fn,
                            uint64_t a1, int a2_reg, uint64_t a2_imm,
                            int a2_sf, uint64_t a3) {
    emit_store_all(e);
    fx_e_mov_imm64(e, FX_SCRATCH_IMM, pc_after);
    fx_e_str_off(e, FX_SCRATCH_IMM, FX_CPU_REG, FX_OFF_RIP, 1);
    fx_e_str_pre(e, 30, 31, -16); /* save LR around the BLR */
    fx_e_mov_reg(e, 0, FX_CPU_REG, 1);
    fx_e_mov_imm64(e, 1, a1);
    if (a2_reg >= 0)
        fx_e_mov_reg(e, 2, (int)fx_arm_reg_for_x86(a2_reg), a2_sf);
    else
        fx_e_mov_imm64(e, 2, a2_imm);
    fx_e_mov_imm64(e, 3, a3);
    fx_e_mov_imm64(e, FX_SCRATCH_CALL, (uint64_t)(uintptr_t)fn);
    fx_e_blr(e, FX_SCRATCH_CALL);
    fx_e_ldr_post(e, 30, 31, 16);
    fx_e_ldr_off(e, 0, FX_CPU_REG, FX_OFF_RIP, 1);
    fx_e_ret(e);
}

/* Emit the terminating control-flow instruction + epilogue(s).
 * Returns 1 on success. */
static int emit_control(fx_emit *e, const fx_insn *in, uint64_t pc,
                        uint64_t pc_after) {
    int rsp = (int)fx_arm_reg_for_x86(FX_RSP);
    switch (in->kind) {
    case FX_I_JMP:
        if (in->dst.kind == FX_OP_REG) {
            int s = (int)fx_arm_reg_for_x86(in->dst.reg);
            emit_epilogue_reg(e, s);
            return 1;
        }
        if (in->dst.kind == FX_OP_MEM) {
            /* Target lives in guest memory: load it, then return it
             * as the next RIP. x17 is free here (no BLR in this path). */
            emit_load_mem(e, pc, pc_after, &in->dst, 8, FX_SCRATCH_CALL);
            emit_epilogue_reg(e, FX_SCRATCH_CALL);
            return 1;
        }
        emit_epilogue_imm(e, in->target);
        return 1;
    case FX_I_JCC: {
        if (in->cc == FX_CC_P || in->cc == FX_CC_NP) return 0;
        int cond = fx_arm_cond_for_cc(in->cc);
        int taken = fx_emit_label(e);
        int done = fx_emit_label(e);
        fx_e_b_cond(e, cond, taken);
        /* fall-through */
        emit_epilogue_imm(e, pc_after);
        fx_emit_place(e, taken);
        emit_epilogue_imm(e, in->target);
        fx_emit_place(e, done);
        (void)done;
        return 1; }
    case FX_I_CALL: {
        int target_arm = -1;
        if (in->dst.kind == FX_OP_MEM) {
            /* Load the target into x17 FIRST: the push below moves
             * RSP, which would corrupt a stack-relative operand. */
            emit_load_mem(e, pc, pc_after, &in->dst, 8, FX_SCRATCH_CALL);
            target_arm = FX_SCRATCH_CALL;
        }
        /* push return address onto the guest stack */
        fx_e_mov_imm64(e, FX_SCRATCH_IMM, pc_after);
        if (paging_on) {
            emit_push_paged(e, pc, pc_after, FX_SCRATCH_IMM);
        } else {
            fx_e_sub_imm(e, rsp, rsp, 8, 1, 0);
            fx_e_ldr_off(e, 16, FX_CPU_REG, FX_OFF_MEM, 1);
            fx_e_add_reg(e, 16, 16, rsp, 1, 0);
            fx_e_str_off(e, FX_SCRATCH_IMM, 16, 0, 1);
        }
        if (in->dst.kind == FX_OP_REG) {
            int s = (int)fx_arm_reg_for_x86(in->dst.reg);
            emit_epilogue_reg(e, s);
            return 1;
        }
        if (target_arm >= 0) {
            emit_epilogue_reg(e, target_arm);
            return 1;
        }
        emit_epilogue_imm(e, in->target);
        return 1; }
    case FX_I_RET:
        if (paging_on) {
            int fault = fx_emit_label(e);
            fx_e_mov_reg(e, FX_SCRATCH_ADDR, rsp, 1);
            emit_translate_call(e, 0, fault);
            fx_e_ldr_off(e, FX_SCRATCH_CALL, 0, 0, 1);
            fx_e_add_imm(e, rsp, rsp, 8, 1, 0);
            emit_epilogue_reg(e, FX_SCRATCH_CALL);
            fx_emit_place(e, fault);
            emit_restore_saved(e);
            emit_epilogue_imm(e, pc);
            return 1;
        }
        fx_e_ldr_off(e, 16, FX_CPU_REG, FX_OFF_MEM, 1);
        fx_e_add_reg(e, 16, 16, rsp, 1, 0);
        fx_e_ldr_off(e, 0, 16, 0, 1);
        fx_e_add_imm(e, rsp, rsp, 8, 1, 0);
        emit_epilogue_reg(e, 0);
        return 1;
    case FX_I_SYSCALL:
        emit_store_all(e);
        fx_e_mov_imm64(e, FX_SCRATCH_IMM, pc_after);
        fx_e_str_off(e, FX_SCRATCH_IMM, FX_CPU_REG, FX_OFF_RIP, 1);
        /* BLR overwrites x30 (LR), which the block's final RET needs
         * in order to return to the trampoline, so save/restore it
         * around the call. */
        fx_e_str_pre(e, 30, 31, -16); /* str x30, [sp, #-16]! */
        fx_e_mov_reg(e, 0, FX_CPU_REG, 1);
        fx_e_mov_imm64(e, FX_SCRATCH_CALL, (uint64_t)(uintptr_t)fx_hostcall);
        fx_e_blr(e, FX_SCRATCH_CALL);
        fx_e_ldr_post(e, 30, 31, 16); /* ldr x30, [sp], #16 */
        fx_e_ldr_off(e, 0, FX_CPU_REG, FX_OFF_RIP, 1);
        fx_e_ret(e);
        return 1;
    case FX_I_HLT:
        emit_store_all(e);
        fx_e_mov_imm64(e, FX_SCRATCH_IMM, 1);
        fx_e_str_off(e, FX_SCRATCH_IMM, FX_CPU_REG, FX_OFF_HALTED, 1);
        fx_e_mov_imm64(e, 0, pc_after);
        fx_e_ret(e);
        return 1;
    case FX_I_MOV_CR_TO:
        emit_host_call2(e, pc_after, fx_cr_write, (uint64_t)in->cr,
                        in->src.reg, 0, (in->size == 8) ? 1 : 0, 0);
        return 1;
    case FX_I_MOV_CR_FROM:
        emit_host_call2(e, pc_after, fx_cr_read, (uint64_t)in->cr,
                        -1, (uint64_t)in->dst.reg, 1, (uint64_t)in->size);
        return 1;
    /* ---- interrupts (Stage 3): block-ending host calls ---- */
    case FX_I_STI:
        /* fx_sti takes no args; emit_host_call2 still sets RIP. */
        emit_host_call2(e, pc_after, fx_sti, 0, -1, 0, 1, 0);
        return 1;
    case FX_I_CLI:
        emit_host_call2(e, pc_after, fx_cli, 0, -1, 0, 1, 0);
        return 1;
    case FX_I_INT:
        /* fx_int(cpu, vector): the vector is in a1; cpu->rip is
         * pc_after (the return address) when the helper runs. */
        emit_host_call2(e, pc_after, fx_int, (uint64_t)in->imm,
                        -1, 0, 1, 0);
        return 1;
    case FX_I_IRET:
        /* fx_iret pops RIP/CS/RFLAGS from the guest stack and sets
         * cpu->rip; the epilogue reloads it and returns. */
        emit_host_call2(e, pc_after, fx_iret, 0, -1, 0, 1, 0);
        return 1;
    default:
        return 0;
    }
}

fx_block *fx_translate(fx_cpu *cpu, uint64_t rip) {
    if (!fx_plat || !fx_plat->alloc_exec) return NULL;
    paging_on = cpu->paging;
    uint32_t *code = (uint32_t *)fx_plat->alloc_exec(BLOCK_CODE_WORDS * 4);
    if (!code) return NULL;
    fx_emit e;
    fx_emit_init(&e, code, BLOCK_CODE_WORDS);
    emit_prologue(&e);

    uint64_t pc = rip;
    int n = 0;
    int done = 0;
    for (; n < BLOCK_MAX_INSNS && !done; n++) {
        fx_insn in;
        int len = fx_decode(cpu, pc, &in);
        if (len == 0) break; /* unknown: end block before it */
        uint64_t pc_after = pc + len;
        if (cpu->trace) {
            fx_log("  [x86->ARM] 0x%llx: ", (unsigned long long)pc);
            for (int i = 0; i < len; i++)
                fx_log("%02x ", in.bytes[i]);
            fx_log(" %s\n", in.text);
        }
        if (is_control(&in)) {
            if (!emit_control(&e, &in, pc, pc_after)) break;
            n++;
            done = 1;
            break;
        }
        if (!emit_insn(&e, cpu, &in, pc, pc_after)) break;
        pc = pc_after;
    }
    if (n == 0) {
        /* First instruction not translatable: no block. */
        return NULL;
    }
    if (!done) {
        /* Block ended by unknown insn, untranslatable insn, or the
         * instruction cap: fall through to `pc`. */
        emit_epilogue_imm(&e, pc);
    }
    fx_emit_resolve(&e);

    fx_block *b = (fx_block *)malloc(sizeof(*b));
    if (!b) return NULL;
    b->guest_rip = rip;
    b->code = code;
    b->code_words = e.len;
    b->code_bytes = e.len * 4;
    b->n_insns = n;
    b->next = NULL;
    cpu->insns_translated += (uint64_t)n;
    if (fx_plat->flush_icache) fx_plat->flush_icache(code, b->code_bytes);
    if (cpu->trace) {
        fx_log("  [ARM64] block @0x%llx: %d x86 insns -> %zu ARM64 words:",
               (unsigned long long)rip, n, b->code_words);
        for (size_t i = 0; i < b->code_words; i++)
            fx_log(" %08x", b->code[i]);
        fx_log("\n");
    }
    return b;
}
