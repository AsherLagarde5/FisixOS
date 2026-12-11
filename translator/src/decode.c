/* fx86 decoder: x86_64 subset (see README for the exact coverage list). */
#include "fx86.h"

static const char *reg_names[16] = {
    "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"
};

const char *fx_reg_name(int reg) {
    return (reg >= 0 && reg < 16) ? reg_names[reg] : "???";
}

static const char *cc_names[16] = {
    "o", "no", "b", "ae", "e", "ne", "be", "a",
    "s", "ns", "p", "np", "l", "ge", "le", "g"
};

int fx_cc_name(int cc, char *buf, size_t n) {
    if (cc < 0 || cc > 15) return -1;
    snprintf(buf, n, "j%s", cc_names[cc]);
    return 0;
}

static uint8_t rd8(fx_cpu *cpu, uint64_t a) {
    if (!cpu->paging) {
        if (a >= cpu->mem_size) return 0;
        return cpu->mem[a];
    }
    /* Instruction fetch goes through the page tables when paging
     * is on (Stage 2): a is a guest VA. A fault sets fault_code
     * and returns 0; fx_decode turns that into a failed decode. */
    uint64_t pa;
    if (fx_translate_addr(cpu, a, 0, &pa) != 0) return 0;
    if (pa >= cpu->mem_size) return 0;
    return cpu->mem[pa];
}

/* Copy the instruction bytes into out->bytes via rd8 (translated). */
static void copy_insn_bytes(fx_cpu *cpu, fx_insn *out, uint64_t start) {
    int n = out->len < 15 ? out->len : 15;
    for (int i = 0; i < n; i++) out->bytes[i] = rd8(cpu, start + (uint64_t)i);
}
static uint32_t rd32(fx_cpu *cpu, uint64_t a) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= (uint32_t)rd8(cpu, a + i) << (8 * i);
    return v;
}

static void op_reg(fx_operand *o, int reg, int size) {
    memset(o, 0, sizeof(*o));
    o->kind = FX_OP_REG; o->reg = reg; o->base = -1; o->index = -1;
    (void)size;
}
static void op_imm(fx_operand *o, uint64_t imm) {
    memset(o, 0, sizeof(*o));
    o->kind = FX_OP_IMM; o->imm = imm; o->base = -1; o->index = -1;
}

/* Decode a ModRM byte (+ optional SIB + displacement) starting at `p`.
 * `rex` carries REX.R/X/B. Fills `op` (OP_MEM or OP_REG) and returns the
 * number of bytes consumed after the ModRM byte, or -1 on unsupported
 * addressing (e.g. SIB with no base and mod=00 is RIP-relative-like and
 * is handled; absolute disp32 without base is rejected). */
static int decode_modrm(fx_cpu *cpu, uint64_t pc, int rex,
                        fx_operand *op, int *reg_out) {
    uint8_t modrm = rd8(cpu, pc);
    int mod = (modrm >> 6) & 3;
    int reg = ((modrm >> 3) & 7) | ((rex & 0x04) ? 8 : 0);
    int rm_field = modrm & 7; /* raw rm field: SIB/RIP-relative checks use this */
    int rm  = rm_field | ((rex & 0x01) ? 8 : 0);
    int n = 1; /* ModRM byte */
    *reg_out = reg;
    if (mod == 3) {
        op_reg(op, rm, 0);
        return n;
    }
    memset(op, 0, sizeof(*op));
    op->kind = FX_OP_MEM;
    op->base = -1; op->index = -1; op->scale = 1; op->disp = 0; op->rip_rel = 0;
    if (rm_field == 4) {
        /* SIB byte */
        uint8_t sib = rd8(cpu, pc + n); n++;
        int scale = 1 << ((sib >> 6) & 3);
        int index = ((sib >> 3) & 7) | ((rex & 0x02) ? 8 : 0);
        int base  = (sib & 7) | ((rex & 0x01) ? 8 : 0);
        op->scale = scale;
        op->index = (index == 4 && !(rex & 0x02)) ? -1 : index; /* no index */
        if (mod == 0 && (sib & 7) == 5) {
            /* no base: disp32 only */
            op->base = -1;
            op->disp = (int32_t)rd32(cpu, pc + n); n += 4;
            return n;
        }
        op->base = base;
    } else if (mod == 0 && rm_field == 5) {
        /* RIP-relative disp32 */
        op->rip_rel = 1;
        op->disp = (int32_t)rd32(cpu, pc + n); n += 4;
        return n;
    } else {
        op->base = rm;
    }
    if (mod == 1) {
        op->disp = (int8_t)rd8(cpu, pc + n); n += 1;
    } else if (mod == 2) {
        op->disp = (int32_t)rd32(cpu, pc + n); n += 4;
    }
    return n;
}

static void fmt_operand(const fx_operand *o, int size, char *buf, size_t n) {
    if (o->kind == FX_OP_REG) {
        if (size == 4)
            snprintf(buf, n, "%s",
                     (o->reg < 8) ? (const char *[]){"eax","ecx","edx","ebx","esp","ebp","esi","edi"}[o->reg]
                                  : (const char *[]){"r8d","r9d","r10d","r11d","r12d","r13d","r14d","r15d"}[o->reg - 8]);
        else
            snprintf(buf, n, "%s", fx_reg_name(o->reg));
    } else if (o->kind == FX_OP_MEM) {
        char tmp[96] = {0};
        if (o->rip_rel) {
            snprintf(tmp, sizeof(tmp), "[rip%+lld]", (long long)o->disp);
        } else if (o->base < 0 && o->index < 0) {
            snprintf(tmp, sizeof(tmp), "[0x%llx]", (unsigned long long)o->disp);
        } else if (o->index >= 0) {
            if (o->disp)
                snprintf(tmp, sizeof(tmp), "[%s+%s*%d%+lld]", fx_reg_name(o->base),
                         fx_reg_name(o->index), o->scale, (long long)o->disp);
            else
                snprintf(tmp, sizeof(tmp), "[%s+%s*%d]", fx_reg_name(o->base),
                         fx_reg_name(o->index), o->scale);
        } else if (o->disp) {
            snprintf(tmp, sizeof(tmp), "[%s%+lld]", fx_reg_name(o->base), (long long)o->disp);
        } else {
            snprintf(tmp, sizeof(tmp), "[%s]", fx_reg_name(o->base));
        }
        snprintf(buf, n, "%s", tmp);
    } else if (o->kind == FX_OP_IMM) {
        snprintf(buf, n, "0x%llx", (unsigned long long)o->imm);
    } else {
        snprintf(buf, n, "?");
    }
}

static void build_text(fx_insn *in, const char *mnem) {
    char a[96], b[96];
    if (in->kind == FX_I_JCC) {
        char cc[8]; fx_cc_name(in->cc, cc, sizeof(cc));
        snprintf(in->text, sizeof(in->text), "%s 0x%llx", cc,
                 (unsigned long long)in->target);
        return;
    }
    if (in->kind == FX_I_JMP || in->kind == FX_I_CALL) {
        if (in->dst.kind == FX_OP_IMM || in->dst.kind == FX_OP_NONE)
            snprintf(in->text, sizeof(in->text), "%s 0x%llx", mnem,
                     (unsigned long long)in->target);
        else {
            fmt_operand(&in->dst, in->size, a, sizeof(a));
            snprintf(in->text, sizeof(in->text), "%s %s", mnem, a);
        }
        return;
    }
    if (in->kind == FX_I_RET || in->kind == FX_I_NOP ||
        in->kind == FX_I_HLT || in->kind == FX_I_SYSCALL ||
        in->kind == FX_I_STI || in->kind == FX_I_CLI ||
        in->kind == FX_I_IRET) {
        snprintf(in->text, sizeof(in->text), "%s", mnem);
        return;
    }
    if (in->kind == FX_I_INT) {
        snprintf(in->text, sizeof(in->text), "int 0x%llx",
                 (unsigned long long)in->imm);
        return;
    }
    if (in->kind == FX_I_MOV_CR_FROM) {
        snprintf(in->text, sizeof(in->text), "mov %s, cr%d",
                 fx_reg_name(in->dst.reg), in->cr);
        return;
    }
    if (in->kind == FX_I_MOV_CR_TO) {
        snprintf(in->text, sizeof(in->text), "mov cr%d, %s",
                 in->cr, fx_reg_name(in->src.reg));
        return;
    }
    if (in->kind == FX_I_WRMSR || in->kind == FX_I_RDMSR ||
        in->kind == FX_I_CLTS) {
        snprintf(in->text, sizeof(in->text), "%s", mnem);
        return;
    }
    fmt_operand(&in->dst, in->size, a, sizeof(a));
    if (in->src.kind == FX_OP_NONE) {
        snprintf(in->text, sizeof(in->text), "%s %s", mnem, a);
    } else if (in->has_imm) {
        fmt_operand(&in->src, in->size, b, sizeof(b));
        snprintf(in->text, sizeof(in->text), "%s %s, %s, 0x%llx", mnem, a, b,
                 (unsigned long long)in->imm);
    } else {
        fmt_operand(&in->src, in->size, b, sizeof(b));
        snprintf(in->text, sizeof(in->text), "%s %s, %s", mnem, a, b);
    }
}

static int decode_inner(fx_cpu *cpu, uint64_t rip, fx_insn *out) {
    memset(out, 0, sizeof(*out));
    out->kind = FX_I_UNKNOWN;
    out->size = 4;
    uint64_t p = rip;
    int rex = 0;
    int op66 = 0;
    /* Prefixes: REX, 0x66, 0xF2/0xF3 (ignored, not supported for string ops). */
    for (;;) {
        uint8_t b = rd8(cpu, p);
        if (b >= 0x40 && b <= 0x4F) { rex = b; p++; continue; }
        if (b == 0x66) { op66 = 1; p++; continue; }
        if (b == 0xF2 || b == 0xF3) { p++; continue; }
        break;
    }
    /* 0x66 is harmless on 0F 01 (group 7): those ops are 16-bit or
     * memory-descriptor by nature, so don't reject them. */
    if (op66 && !(rd8(cpu, p) == 0x0F && rd8(cpu, p + 1) == 0x01))
        return 0; /* 16-bit operand size: not covered in v1 */
    int w = (rex & 0x08) ? 8 : 4;
    out->size = w;
    uint8_t op = rd8(cpu, p);
    uint64_t start = rip;

    /* Two-byte opcodes. */
    if (op == 0x0F) {
        uint8_t op2 = rd8(cpu, p + 1);
        if (op2 >= 0x80 && op2 <= 0x8F) {
            int32_t rel = (int32_t)rd32(cpu, p + 2);
            out->kind = FX_I_JCC;
            out->cc = op2 & 0x0F;
            out->target = p + 6 + rel;
            out->len = (int)(p + 6 - start);
            build_text(out, "jcc");
            copy_insn_bytes(cpu, out, start);
            return out->len;
        }
        if (op2 == 0x05) { /* syscall */
            out->kind = FX_I_SYSCALL;
            out->len = (int)(p + 2 - start);
            build_text(out, "syscall");
            copy_insn_bytes(cpu, out, start);
            return out->len;
        }
        if (op2 == 0xB6 || op2 == 0xB7) { /* movzx r, r/m8 or r/m16 */
            int reg = 0;
            int n = decode_modrm(cpu, p + 2, rex, &out->dst, &reg);
            if (n < 0) return 0;
            uint64_t after = p + 2 + n;
            fx_operand regop; op_reg(&regop, reg, w);
            out->kind = FX_I_MOVZX;
            out->src = out->dst; out->dst = regop;
            out->src_size = (op2 == 0xB6) ? 1 : 2;
            out->len = (int)(after - start);
            build_text(out, "movzx");
            copy_insn_bytes(cpu, out, start);
            return out->len;
        }
        if (op2 == 0xAF) { /* imul r, r/m */
            int reg = 0;
            int n = decode_modrm(cpu, p + 2, rex, &out->dst, &reg);
            if (n < 0) return 0;
            uint64_t after = p + 2 + n;
            fx_operand regop; op_reg(&regop, reg, w);
            out->kind = FX_I_IMUL;
            out->src = out->dst; out->dst = regop;
            out->len = (int)(after - start);
            build_text(out, "imul");
            copy_insn_bytes(cpu, out, start);
            return out->len;
        }
        if (op2 == 0x20 || op2 == 0x22) { /* mov r, CR / mov CR, r */
            int reg = 0;
            int n = decode_modrm(cpu, p + 2, rex, &out->dst, &reg);
            if (n < 0) return 0;
            if (out->dst.kind != FX_OP_REG) return 0; /* CR moves are reg-only */
            uint64_t after = p + 2 + n;
            out->cr = reg; /* ModRM reg field (REX.R applies) = CR number */
            if (op2 == 0x20) {
                out->kind = FX_I_MOV_CR_FROM;
                out->src.kind = FX_OP_NONE;
            } else {
                out->kind = FX_I_MOV_CR_TO;
                out->src = out->dst; /* GPR */
                out->dst.kind = FX_OP_NONE;
            }
            out->len = (int)(after - start);
            build_text(out, "mov");
            copy_insn_bytes(cpu, out, start);
            return out->len;
        }
        if (op2 == 0x30) { /* wrmsr */
            out->kind = FX_I_WRMSR;
            out->len = (int)(p + 2 - start);
            build_text(out, "wrmsr");
            copy_insn_bytes(cpu, out, start);
            return out->len;
        }
        if (op2 == 0x32) { /* rdmsr */
            out->kind = FX_I_RDMSR;
            out->len = (int)(p + 2 - start);
            build_text(out, "rdmsr");
            copy_insn_bytes(cpu, out, start);
            return out->len;
        }
        if (op2 == 0x06) { /* clts */
            out->kind = FX_I_CLTS;
            out->len = (int)(p + 2 - start);
            build_text(out, "clts");
            copy_insn_bytes(cpu, out, start);
            return out->len;
        }
        if (op2 == 0x01) { /* group 7: lgdt/lidt/smsw/lmsw/invlpg */
            int reg = 0;
            int n = decode_modrm(cpu, p + 2, rex, &out->dst, &reg);
            if (n < 0) return 0;
            uint64_t after = p + 2 + n;
            const char *mnem7 = "?";
            switch (reg & 7) { /* reg field is an opcode extension here */
            case 2: out->kind = FX_I_LGDT; mnem7 = "lgdt"; break;
            case 3: out->kind = FX_I_LIDT; mnem7 = "lidt"; break;
            case 4: out->kind = FX_I_SMSW; mnem7 = "smsw"; out->size = 2; break;
            case 6: out->kind = FX_I_LMSW; mnem7 = "lmsw"; out->size = 2; break;
            case 7: out->kind = FX_I_INVLPG; mnem7 = "invlpg"; break;
            default: return 0;
            }
            if ((reg & 7) == 2 || (reg & 7) == 3 || (reg & 7) == 7) {
                if (out->dst.kind != FX_OP_MEM) return 0;
            }
            out->len = (int)(after - start);
            build_text(out, mnem7);
            copy_insn_bytes(cpu, out, start);
            return out->len;
        }
        return 0;
    }

    /* MOV r, imm (B8..BF). */
    if (op >= 0xB8 && op <= 0xBF) {
        int reg = (op - 0xB8) | ((rex & 0x01) ? 8 : 0);
        op_reg(&out->dst, reg, w);
        if (w == 8) {
            uint64_t imm = 0;
            for (int i = 0; i < 8; i++) imm |= (uint64_t)rd8(cpu, p + 1 + i) << (8 * i);
            op_imm(&out->src, imm);
            out->len = (int)(p + 9 - start);
        } else {
            uint32_t imm = rd32(cpu, p + 1);
            op_imm(&out->src, imm);
            out->len = (int)(p + 5 - start);
        }
        out->kind = FX_I_MOV;
        build_text(out, "mov");
        copy_insn_bytes(cpu, out, start);
        return out->len;
    }
    /* PUSH r (50..57), POP r (58..5F). */
    if (op >= 0x50 && op <= 0x57) {
        int reg = (op - 0x50) | ((rex & 0x01) ? 8 : 0);
        op_reg(&out->dst, reg, 8);
        out->kind = FX_I_PUSH; out->size = 8;
        out->len = (int)(p + 1 - start);
        build_text(out, "push");
        copy_insn_bytes(cpu, out, start);
        return out->len;
    }
    if (op >= 0x58 && op <= 0x5F) {
        int reg = (op - 0x58) | ((rex & 0x01) ? 8 : 0);
        op_reg(&out->dst, reg, 8);
        out->kind = FX_I_POP; out->size = 8;
        out->len = (int)(p + 1 - start);
        build_text(out, "pop");
        copy_insn_bytes(cpu, out, start);
        return out->len;
    }
    /* Jcc rel8 (70..7F). */
    if (op >= 0x70 && op <= 0x7F) {
        int8_t rel = (int8_t)rd8(cpu, p + 1);
        out->kind = FX_I_JCC;
        out->cc = op & 0x0F;
        out->target = p + 2 + rel;
        out->len = (int)(p + 2 - start);
        build_text(out, "jcc");
        copy_insn_bytes(cpu, out, start);
        return out->len;
    }

    switch (op) {
    case 0x90: out->kind = FX_I_NOP; out->len = (int)(p + 1 - start);
        build_text(out, "nop"); break;
    case 0xF4: out->kind = FX_I_HLT; out->len = (int)(p + 1 - start);
        build_text(out, "hlt"); break;
    case 0xFA: out->kind = FX_I_CLI; out->len = (int)(p + 1 - start);
        build_text(out, "cli"); break;
    case 0xFB: out->kind = FX_I_STI; out->len = (int)(p + 1 - start);
        build_text(out, "sti"); break;
    case 0xCC: out->kind = FX_I_INT; out->imm = 3; /* int3 */
        out->len = (int)(p + 1 - start);
        build_text(out, "int"); break;
    case 0xCD: { /* int imm8 */
        out->kind = FX_I_INT; out->imm = rd8(cpu, p + 1);
        out->len = (int)(p + 2 - start);
        build_text(out, "int"); break; }
    case 0xCF: out->kind = FX_I_IRET; out->size = 8; /* iretq in 64-bit mode */
        out->len = (int)(p + 1 - start);
        build_text(out, "iret"); break;
    case 0xC3: out->kind = FX_I_RET; out->len = (int)(p + 1 - start);
        build_text(out, "ret"); break;
    case 0xE9: { /* jmp rel32 */
        int32_t rel = (int32_t)rd32(cpu, p + 1);
        out->kind = FX_I_JMP; out->target = p + 5 + rel;
        out->len = (int)(p + 5 - start); build_text(out, "jmp"); break; }
    case 0xEB: { /* jmp rel8 */
        int8_t rel = (int8_t)rd8(cpu, p + 1);
        out->kind = FX_I_JMP; out->target = p + 2 + rel;
        out->len = (int)(p + 2 - start); build_text(out, "jmp"); break; }
    case 0xE8: { /* call rel32 */
        int32_t rel = (int32_t)rd32(cpu, p + 1);
        out->kind = FX_I_CALL; out->target = p + 5 + rel;
        out->len = (int)(p + 5 - start); build_text(out, "call"); break; }
    case 0x68: { /* push imm32 (sign-extended) */
        int32_t imm = (int32_t)rd32(cpu, p + 1);
        op_imm(&out->dst, (uint64_t)(int64_t)imm);
        out->kind = FX_I_PUSH; out->size = 8;
        out->len = (int)(p + 5 - start); build_text(out, "push"); break; }
    case 0x6A: { /* push imm8 (sign-extended) */
        int8_t imm = (int8_t)rd8(cpu, p + 1);
        op_imm(&out->dst, (uint64_t)(int64_t)imm);
        out->kind = FX_I_PUSH; out->size = 8;
        out->len = (int)(p + 2 - start); build_text(out, "push"); break; }
    case 0x05: case 0x0D: case 0x25: case 0x2D:
    case 0x35: case 0x3D: case 0xA9: { /* accumulator, imm32 */
        uint32_t imm32 = rd32(cpu, p + 1);
        op_reg(&out->dst, FX_RAX, w);
        op_imm(&out->src, (uint64_t)(int64_t)(int32_t)imm32);
        const char *mnem2 = "?";
        switch (op) {
        case 0x05: out->kind = FX_I_ADD; mnem2 = "add"; break;
        case 0x0D: out->kind = FX_I_OR; mnem2 = "or"; break;
        case 0x25: out->kind = FX_I_AND; mnem2 = "and"; break;
        case 0x2D: out->kind = FX_I_SUB; mnem2 = "sub"; break;
        case 0x35: out->kind = FX_I_XOR; mnem2 = "xor"; break;
        case 0x3D: out->kind = FX_I_CMP; mnem2 = "cmp"; break;
        case 0xA9: out->kind = FX_I_TEST; mnem2 = "test"; break;
        }
        out->len = (int)(p + 5 - start); build_text(out, mnem2); break; }
    case 0x88: case 0x89: case 0x8A: case 0x8B:
    case 0x01: case 0x03: case 0x29: case 0x2B:
    case 0x31: case 0x33: case 0x09: case 0x0B:
    case 0x21: case 0x23: case 0x39: case 0x3B:
    case 0x85: case 0x8D: case 0x63:
    case 0xC6: case 0xC7: case 0x83: case 0x81:
    case 0x69: case 0x6B:
    case 0xFF: case 0xC1: case 0xD3: {
        int reg = 0;
        int n = decode_modrm(cpu, p + 1, rex, &out->dst, &reg);
        if (n < 0) return 0;
        uint64_t after = p + 1 + n;
        fx_operand regop; op_reg(&regop, reg, w);
        const char *mnem = "?";
        switch (op) {
        case 0x88: case 0x8A:
            return 0; /* 8-bit MOV: not covered in v1 */
        case 0x89: /* mov r/m, r: dst is the r/m operand */
            out->kind = FX_I_MOV; mnem = "mov";
            out->src = regop;
            break;
        case 0x8B: /* mov r, r/m: dst is the register */
            out->kind = FX_I_MOV; mnem = "mov";
            out->src = out->dst; out->dst = regop;
            break;
        case 0x8D: /* lea r, m */
            if (out->dst.kind != FX_OP_MEM) return 0;
            out->kind = FX_I_LEA; mnem = "lea";
            out->src = out->dst; out->dst = regop;
            break;
        case 0x63: /* movsxd r64, r/m32 */
            if (w != 8) return 0;
            out->kind = FX_I_MOVSXD; mnem = "movsxd";
            out->src = out->dst; out->dst = regop; out->size = 4;
            break;
        case 0x01: case 0x03:
            out->kind = FX_I_ADD; mnem = "add";
            if (op == 0x01) { out->src = regop; }
            else { out->src = out->dst; out->dst = regop; }
            break;
        case 0x29: case 0x2B:
            out->kind = FX_I_SUB; mnem = "sub";
            if (op == 0x29) { out->src = regop; }
            else { out->src = out->dst; out->dst = regop; }
            break;
        case 0x31: case 0x33:
            out->kind = FX_I_XOR; mnem = "xor";
            if (op == 0x31) { out->src = regop; }
            else { out->src = out->dst; out->dst = regop; }
            break;
        case 0x09: case 0x0B:
            out->kind = FX_I_OR; mnem = "or";
            if (op == 0x09) { out->src = regop; }
            else { out->src = out->dst; out->dst = regop; }
            break;
        case 0x21: case 0x23:
            out->kind = FX_I_AND; mnem = "and";
            if (op == 0x21) { out->src = regop; }
            else { out->src = out->dst; out->dst = regop; }
            break;
        case 0x39: case 0x3B:
            out->kind = FX_I_CMP; mnem = "cmp";
            if (op == 0x39) { out->src = regop; }
            else { out->src = out->dst; out->dst = regop; }
            break;
        case 0x85: /* test r/m, r */
            out->kind = FX_I_TEST; mnem = "test";
            out->src = regop;
            break;
        case 0x69: case 0x6B: { /* imul r, r/m, imm32/imm8 */
            uint64_t imm;
            if (op == 0x69) { imm = (uint64_t)(int64_t)(int32_t)rd32(cpu, after); after += 4; }
            else { imm = (uint64_t)(int64_t)(int8_t)rd8(cpu, after); after += 1; }
            out->kind = FX_I_IMUL; mnem = "imul";
            out->src = out->dst; out->dst = regop;
            out->has_imm = 1; out->imm = imm;
            break; }
        case 0xC6: case 0xC7: { /* mov r/m, imm */
            uint64_t imm;
            if (op == 0xC6) { imm = rd8(cpu, after); after += 1; }
            else if (w == 8) { imm = (uint64_t)(int64_t)(int32_t)rd32(cpu, after); after += 4; }
            else { imm = rd32(cpu, after); after += 4; }
            if (op == 0xC6) return 0; /* 8-bit stores not covered */
            out->kind = FX_I_MOV; mnem = "mov";
            op_imm(&out->src, imm);
            break; }
        case 0x83: case 0x81: { /* group 1: alu r/m, imm */
            uint64_t imm;
            if (op == 0x83) { imm = (uint64_t)(int64_t)(int8_t)rd8(cpu, after); after += 1; }
            else if (w == 8) { imm = (uint64_t)(int64_t)(int32_t)rd32(cpu, after); after += 4; }
            else { imm = rd32(cpu, after); after += 4; }
            op_imm(&out->src, imm);
            switch (reg) {
            case 0: out->kind = FX_I_ADD; mnem = "add"; break;
            case 1: out->kind = FX_I_OR; mnem = "or"; break;
            case 2: return 0; /* adc */
            case 3: return 0; /* sbb */
            case 4: out->kind = FX_I_AND; mnem = "and"; break;
            case 5: out->kind = FX_I_SUB; mnem = "sub"; break;
            case 6: out->kind = FX_I_XOR; mnem = "xor"; break;
            case 7: out->kind = FX_I_CMP; mnem = "cmp"; break;
            default: return 0;
            }
            break; }
        case 0xFF: /* group 5 */
            switch (reg) {
            case 0: out->kind = FX_I_INC; mnem = "inc"; out->src.kind = FX_OP_NONE; break;
            case 1: out->kind = FX_I_DEC; mnem = "dec"; out->src.kind = FX_OP_NONE; break;
            case 2: /* call r/m (reg or mem: UEFI calls through pointers) */
                if (out->dst.kind != FX_OP_REG && out->dst.kind != FX_OP_MEM) return 0;
                out->kind = FX_I_CALL; mnem = "call"; out->src.kind = FX_OP_NONE; break;
            case 4: /* jmp r/m (reg or mem) */
                if (out->dst.kind != FX_OP_REG && out->dst.kind != FX_OP_MEM) return 0;
                out->kind = FX_I_JMP; mnem = "jmp"; out->src.kind = FX_OP_NONE; break;
            case 6: /* push r/m */
                if (out->dst.kind != FX_OP_REG) return 0;
                out->kind = FX_I_PUSH; mnem = "push"; out->size = 8; out->src.kind = FX_OP_NONE; break;
            default: return 0;
            }
            break;
        case 0xC1: /* shifts by imm8 */
            if (out->dst.kind != FX_OP_REG) {
                /* memory shifts: interpreter only; translator rejects */
                if (reg == 4 || reg == 5 || reg == 7) {
                    /* still decodable; mark kind and let translator refuse */
                } else return 0;
            }
            {
                uint8_t sh = rd8(cpu, after); after += 1;
                op_imm(&out->src, sh);
                switch (reg) {
                case 4: out->kind = FX_I_SHL; mnem = "shl"; break;
                case 5: out->kind = FX_I_SHR; mnem = "shr"; break;
                case 7: out->kind = FX_I_SAR; mnem = "sar"; break;
                default: return 0;
                }
            }
            break;
        case 0xD3: /* shifts by CL */
            if (out->dst.kind != FX_OP_REG) return 0;
            op_imm(&out->src, 0); /* amount comes from CL at run time */
            switch (reg) {
            case 4: out->kind = FX_I_SHL; mnem = "shl"; break;
            case 5: out->kind = FX_I_SHR; mnem = "shr"; break;
            case 7: out->kind = FX_I_SAR; mnem = "sar"; break;
            default: return 0;
            }
            break;
        default:
            return 0;
        }
        out->len = (int)(after - start);
        if (out->kind == FX_I_UNKNOWN) return 0;
        build_text(out, mnem);
        copy_insn_bytes(cpu, out, start);
        return out->len;
    }
    default:
        return 0;
    }
    if (out->kind == FX_I_UNKNOWN) return 0;
    copy_insn_bytes(cpu, out, start);
    return out->len;
}

/* fx_decode: wrapper around decode_inner. A page fault during fetch
 * (fault_pending set by rd8's translation) makes the decode fail, so
 * the caller delivers a #PF instead of executing garbage bytes. */
int fx_decode(fx_cpu *cpu, uint64_t rip, fx_insn *out) {
    cpu->fault_code = 0;
    cpu->fault_addr = 0;
    int len = decode_inner(cpu, rip, out);
    if (cpu->fault_code || cpu->fault_pending) {
        memset(out, 0, sizeof(*out));
        out->kind = FX_I_UNKNOWN;
        out->len = 0;
        return 0;
    }
    return len;
}
