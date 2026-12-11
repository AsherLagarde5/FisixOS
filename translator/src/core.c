/* fx86 core: CPU state, interpreter fallback, guest syscalls, dispatcher.
 *
 * Flags are stored canonically as ARM NZCV (bits 31:28 of cpu->nzcv):
 *   N = result sign, Z = result zero, C = carry (ADD) / NOT-borrow (SUB),
 *   V = signed overflow.
 * The interpreter computes flags in exactly these terms, so a translated
 * block (which leaves real NZCV in the ARM core, saved with MRS) and the
 * interpreter agree with no conversion step. x86 Jcc conditions are
 * evaluated against NZCV with the same mapping as ARM B.cond
 * (e.g. x86 JB, "CF=1 / borrow", is ARM LO, "C=0"). */
#include "fx86.h"
#include "arm64_emit.h"
#include <stdarg.h>
#include <stdlib.h>

const fx_platform *fx_plat;

void fx_log(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (fx_plat && fx_plat->puts) fx_plat->puts(buf);
    else fputs(buf, stdout);
}

/* ---- CPU --------------------------------------------------------------- */
void fx_cpu_init(fx_cpu *cpu, uint8_t *mem, size_t mem_size) {
    memset(cpu, 0, sizeof(*cpu));
    cpu->mem = mem;
    cpu->mem_size = mem_size;
    cpu->regs[FX_RSP] = FX_STACK_TOP;
    cpu->cr0 = 0x60000010ULL; /* x86 reset value (ET|CD|NW, PE=0) */
    cpu->rflags = 0x2;        /* EFLAGS bit 1 is always 1; IF = 0 */
    cpu->cs = 0x10;           /* flat-model code segment */
}

/* Bounds check only (no side effects): a failure is a #PF, and the
 * caller sets fault_addr/fault_code/fault_pending for fx_run to
 * deliver. Never halts here. */
static int mem_ok(fx_cpu *cpu, uint64_t addr, size_t n) {
    if (addr + n > cpu->mem_size || addr + n < addr) return 0;
    return 1;
}

/* ---- guest paging (docs/WINDOWS.md Stage 2) ---------------------------- */
/* Physical (untranslated) read for the page-table walker. Returns 0 on OOB. */
static uint64_t phys_read64(fx_cpu *cpu, uint64_t pa) {
    if (pa + 8 > cpu->mem_size || pa + 8 < pa) return 0;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)cpu->mem[pa + i] << (8 * i);
    return v;
}

static void tlb_flush(fx_cpu *cpu) {
    for (int i = 0; i < 64; i++) cpu->tlb[i].valid = 0;
}

static void tlb_invalidate(fx_cpu *cpu, uint64_t va) {
    int idx = (int)((va >> 12) & 63);
    if (cpu->tlb[idx].valid && cpu->tlb[idx].va_page == (va >> 12))
        cpu->tlb[idx].valid = 0;
}

int fx_translate_addr(fx_cpu *cpu, uint64_t va, int is_write, uint64_t *pa_out) {
    if (!cpu->paging) { *pa_out = va; return 0; }
    uint64_t vpage = va >> 12;
    int idx = (int)(vpage & 63);
    if (cpu->tlb[idx].valid && cpu->tlb[idx].va_page == vpage) {
        *pa_out = cpu->tlb[idx].pa_page | (va & 0xFFF);
        return 0;
    }
    uint64_t table = cpu->cr3 & 0x000FFFFFFFFFF000ULL;
    for (int level = 0; level < 4; level++) {
        int shift = 39 - 9 * level;
        uint64_t entry = phys_read64(cpu, table + ((va >> shift) & 0x1FF) * 8);
        if (!(entry & 1)) {
            cpu->fault_addr = va;
            /* #PF error code: bit 0 = P (1 = protection violation,
             * 0 = not present), bit 1 = W/R (1 = write). A not-present
             * page has P = 0. */
            cpu->fault_code = (is_write ? 2 : 0);
            cpu->fault_pending = 1;
            fx_log("fx86: page fault at VA 0x%llx (not present, level %d)\n",
                   (unsigned long long)va, level);
            return -1;
        }
        if ((entry & 0x80) && level < 3) {
            /* Large page: 1 GiB at level 1, 2 MiB at level 2. */
            int pbits = (level == 1) ? 30 : 21;
            uint64_t mask = (1ULL << pbits) - 1;
            uint64_t base = entry & 0x000FFFFFFFFFF000ULL;
            *pa_out = (base & ~mask) | (va & mask);
            return 0; /* large pages are not TLB-cached in v1 */
        }
        if (level == 3) {
            if (is_write && !(entry & 2)) {
                cpu->fault_addr = va;
                cpu->fault_code = 1 | 2; /* present + write */
                cpu->fault_pending = 1;
                fx_log("fx86: page fault at VA 0x%llx (write to read-only page)\n",
                       (unsigned long long)va);
                return -1;
            }
            uint64_t pa = (entry & 0x000FFFFFFFFFF000ULL) | (va & 0xFFF);
            cpu->tlb[idx].va_page = vpage;
            cpu->tlb[idx].pa_page = pa & ~0xFFFULL;
            cpu->tlb[idx].valid = 1;
            *pa_out = pa;
            return 0;
        }
        table = entry & 0x000FFFFFFFFFF000ULL;
    }
    return -1; /* unreachable */
}

uint64_t fx_translate_host(fx_cpu *cpu, uint64_t va, int is_write) {
    uint64_t pa;
    if (fx_translate_addr(cpu, va, is_write, &pa) != 0)
        return 0; /* fault_pending already set */
    if (pa >= cpu->mem_size) {
        fx_log("fx86: guest memory fault at PA 0x%llx\n",
               (unsigned long long)pa);
        cpu->fault_addr = va;
        cpu->fault_code = 1;
        cpu->fault_pending = 1;
        return 0;
    }
    return (uint64_t)(uintptr_t)(cpu->mem + pa);
}

/* ---- guest memory access (translated when paging is on) ----------------- */
uint64_t fx_read_mem64(fx_cpu *cpu, uint64_t addr) {
    uint64_t pa;
    if (fx_translate_addr(cpu, addr, 0, &pa) != 0) return 0;
    if (!mem_ok(cpu, pa, 8)) { cpu->fault_addr = addr; cpu->fault_code = 1;
        cpu->fault_pending = 1; return 0; }
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)cpu->mem[pa + i] << (8 * i);
    return v;
}
uint32_t fx_read_mem32(fx_cpu *cpu, uint64_t addr) {
    uint64_t pa;
    if (fx_translate_addr(cpu, addr, 0, &pa) != 0) return 0;
    if (!mem_ok(cpu, pa, 4)) { cpu->fault_addr = addr; cpu->fault_code = 1;
        cpu->fault_pending = 1; return 0; }
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= (uint32_t)cpu->mem[pa + i] << (8 * i);
    return v;
}
uint16_t fx_read_mem16(fx_cpu *cpu, uint64_t addr) {
    uint64_t pa;
    if (fx_translate_addr(cpu, addr, 0, &pa) != 0) return 0;
    if (!mem_ok(cpu, pa, 2)) { cpu->fault_addr = addr; cpu->fault_code = 1;
        cpu->fault_pending = 1; return 0; }
    return (uint16_t)cpu->mem[pa] | ((uint16_t)cpu->mem[pa + 1] << 8);
}
uint8_t fx_read_mem8(fx_cpu *cpu, uint64_t addr) {
    uint64_t pa;
    if (fx_translate_addr(cpu, addr, 0, &pa) != 0) return 0;
    if (!mem_ok(cpu, pa, 1)) { cpu->fault_addr = addr; cpu->fault_code = 1;
        cpu->fault_pending = 1; return 0; }
    return cpu->mem[pa];
}
void fx_write_mem64(fx_cpu *cpu, uint64_t addr, uint64_t v) {
    uint64_t pa;
    if (fx_translate_addr(cpu, addr, 1, &pa) != 0) return;
    if (!mem_ok(cpu, pa, 8)) { cpu->fault_addr = addr; cpu->fault_code = 1;
        cpu->fault_pending = 1; return; }
    for (int i = 0; i < 8; i++) cpu->mem[pa + i] = (uint8_t)(v >> (8 * i));
}
void fx_write_mem32(fx_cpu *cpu, uint64_t addr, uint32_t v) {
    uint64_t pa;
    if (fx_translate_addr(cpu, addr, 1, &pa) != 0) return;
    if (!mem_ok(cpu, pa, 4)) { cpu->fault_addr = addr; cpu->fault_code = 1;
        cpu->fault_pending = 1; return; }
    for (int i = 0; i < 4; i++) cpu->mem[pa + i] = (uint8_t)(v >> (8 * i));
}
void fx_write_mem16(fx_cpu *cpu, uint64_t addr, uint16_t v) {
    uint64_t pa;
    if (fx_translate_addr(cpu, addr, 1, &pa) != 0) return;
    if (!mem_ok(cpu, pa, 2)) { cpu->fault_addr = addr; cpu->fault_code = 1;
        cpu->fault_pending = 1; return; }
    cpu->mem[pa] = (uint8_t)v; cpu->mem[pa + 1] = (uint8_t)(v >> 8);
}
void fx_write_mem8(fx_cpu *cpu, uint64_t addr, uint8_t v) {
    uint64_t pa;
    if (fx_translate_addr(cpu, addr, 1, &pa) != 0) return;
    if (!mem_ok(cpu, pa, 1)) { cpu->fault_addr = addr; cpu->fault_code = 1;
        cpu->fault_pending = 1; return; }
    cpu->mem[pa] = v;
}

/* ---- control registers / MSRs / descriptor tables (Stage 2) ------------ */
void fx_cr_write(fx_cpu *cpu, int cr, uint64_t value) {
    switch (cr) {
    case 0:
        cpu->cr0 = value;
        cpu->paging = (int)((value >> 31) & 1);
        tlb_flush(cpu);
        cpu->flush_cache = 1; /* VA->PA mapping may have changed */
        break;
    case 2:
        cpu->cr2 = value;
        break;
    case 3:
        cpu->cr3 = value;
        tlb_flush(cpu);
        cpu->flush_cache = 1;
        break;
    case 4:
        cpu->cr4 = value;
        tlb_flush(cpu);
        break;
    case 8:
        cpu->cr8 = value;
        break;
    default:
        fx_log("fx86: write to CR%d ignored\n", cr);
        break;
    }
}

void fx_cr_read(fx_cpu *cpu, int cr, int dst_reg, int size) {
    uint64_t v = 0;
    switch (cr) {
    case 0: v = cpu->cr0; break;
    case 2: v = cpu->cr2; break;
    case 3: v = cpu->cr3; break;
    case 4: v = cpu->cr4; break;
    case 8: v = cpu->cr8; break;
    default:
        fx_log("fx86: read from CR%d returns 0\n", cr);
        break;
    }
    if (size == 4) v &= 0xFFFFFFFFULL; /* 32-bit MOV from CR zero-extends */
    if (dst_reg >= 0 && dst_reg < 16) cpu->regs[dst_reg] = v;
}

void fx_wrmsr(fx_cpu *cpu) {
    uint32_t msr = (uint32_t)cpu->regs[FX_RCX];
    uint64_t value = (cpu->regs[FX_RDX] << 32) |
                     (cpu->regs[FX_RAX] & 0xFFFFFFFFULL);
    if (msr == 0xC0000080) { cpu->efer = value; return; } /* IA32_EFER */
    /* Local APIC timer MSRs (docs/WINDOWS.md Stage 3). The timer is
     * MMIO-programmed on real hardware; fx86 serves the MSR mirror
     * (the APIC_BASE register, SVR, LVT Timer, Initial/Current Count,
     * Divide Config) so a guest can arm the timer without MMIO. */
    if (msr == 0x1B) { cpu->apic_base = value; return; }        /* APIC_BASE */
    if (msr == 0x80F) { cpu->apic_svr = value; return; }        /* SVR */
    if (msr == 0x832) { /* LVT Timer: vector, mask (bit 16), mode (bit 17) */
        cpu->apic_lvt_timer = value;
        cpu->apic_timer_vector = (int)(value & 0xFF);
        cpu->apic_timer_periodic = (int)((value >> 17) & 1);
        return;
    }
    if (msr == 0x838) { /* Timer Initial Count: arms (or re-arms) it */
        cpu->apic_timer_initial = (uint32_t)value;
        cpu->apic_timer_current = (uint32_t)value;
        cpu->apic_timer_armed = (value != 0);
        cpu->apic_pending = 0;
        return;
    }
    if (msr == 0x839) return; /* Current Count is read-only */
    if (msr == 0x83E) { cpu->apic_timer_divide = (uint32_t)value; return; }
    fx_log("fx86: WRMSR 0x%x ignored (value 0x%llx)\n",
           msr, (unsigned long long)value);
}

void fx_rdmsr(fx_cpu *cpu) {
    uint32_t msr = (uint32_t)cpu->regs[FX_RCX];
    uint64_t value = 0;
    if (msr == 0xC0000080) value = cpu->efer;
    else if (msr == 0x1B) value = cpu->apic_base;
    else if (msr == 0x80F) value = cpu->apic_svr;
    else if (msr == 0x832) value = cpu->apic_lvt_timer;
    else if (msr == 0x838) value = cpu->apic_timer_initial;
    else if (msr == 0x839) value = cpu->apic_timer_current;
    else if (msr == 0x83E) value = cpu->apic_timer_divide;
    else fx_log("fx86: RDMSR 0x%x returns 0\n", msr);
    cpu->regs[FX_RDX] = value >> 32;
    cpu->regs[FX_RAX] = value & 0xFFFFFFFFULL;
}

void fx_clts(fx_cpu *cpu) {
    cpu->cr0 &= ~(1ULL << 3); /* clear CR0.TS */
}

void fx_lgdt(fx_cpu *cpu, uint64_t va) {
    cpu->gdtr_limit = fx_read_mem16(cpu, va);
    cpu->gdtr_base = fx_read_mem64(cpu, va + 2);
}

void fx_lidt(fx_cpu *cpu, uint64_t va) {
    cpu->idtr_limit = fx_read_mem16(cpu, va);
    cpu->idtr_base = fx_read_mem64(cpu, va + 2);
}

void fx_invlpg(fx_cpu *cpu, uint64_t va) {
    tlb_invalidate(cpu, va);
}

void fx_smsw(fx_cpu *cpu, int is_mem, uint64_t reg_or_va) {
    uint16_t v = (uint16_t)(cpu->cr0 & 0xFFFF);
    if (is_mem) fx_write_mem16(cpu, reg_or_va, v);
    else cpu->regs[reg_or_va] = (cpu->regs[reg_or_va] & ~0xFFFFULL) | v;
}

void fx_lmsw(fx_cpu *cpu, int is_mem, uint64_t reg_or_va) {
    uint16_t v = is_mem ? fx_read_mem16(cpu, reg_or_va)
                        : (uint16_t)(cpu->regs[reg_or_va] & 0xFFFF);
    /* LMSW loads CR0 bits 0-15 but can never clear PE (bit 0). */
    cpu->cr0 = (cpu->cr0 & ~0xFFFFULL) | (uint64_t)(v | (cpu->cr0 & 1));
}

/* ---- interrupts / exceptions (docs/WINDOWS.md Stage 3) ------------------ */
/* Build a guest-visible RFLAGS from the ARM NZCV store + the IF bit.
 * CF is approximate after SUB/CMP (ARM C = NOT x86 CF there); PF/AF
 * are not tracked (read 0). Bit 1 is always 1, as on real hardware. */
uint64_t fx_build_rflags(fx_cpu *cpu) {
    uint64_t f = 0x2;
    uint32_t nzcv = (uint32_t)cpu->nzcv;
    if (nzcv & (1u << 29)) f |= 1ULL << 0;  /* ARM C -> CF */
    if (nzcv & (1u << 28)) f |= 1ULL << 11; /* ARM V -> OF */
    if (nzcv & (1u << 31)) f |= 1ULL << 7;  /* ARM N -> SF */
    if (nzcv & (1u << 30)) f |= 1ULL << 6;  /* ARM Z -> ZF */
    if (cpu->rflags & FX_RFLAGS_IF) f |= FX_RFLAGS_IF;
    return f;
}

void fx_restore_rflags(fx_cpu *cpu, uint64_t f) {
    uint32_t nzcv = 0;
    if (f & (1ULL << 0)) nzcv |= 1u << 29;  /* CF -> ARM C */
    if (f & (1ULL << 11)) nzcv |= 1u << 28; /* OF -> ARM V */
    if (f & (1ULL << 7)) nzcv |= 1u << 31;  /* SF -> ARM N */
    if (f & (1ULL << 6)) nzcv |= 1u << 30;  /* ZF -> ARM Z */
    cpu->nzcv = nzcv;
    if (f & FX_RFLAGS_IF) cpu->rflags |= FX_RFLAGS_IF;
    else cpu->rflags &= ~FX_RFLAGS_IF;
}

int fx_deliver_exception(fx_cpu *cpu, int vector, uint64_t error_code,
                         int has_error_code, uint64_t fault_rip) {
    /* The gate must fit inside the IDT (IDTR limit is a byte count). */
    if (cpu->idtr_limit < (uint16_t)(vector * 16 + 15)) return -1;
    uint64_t gate = cpu->idtr_base + (uint64_t)vector * 16;
    uint64_t q0 = fx_read_mem64(cpu, gate);
    if (cpu->fault_pending) { cpu->fault_pending = 0; return -1; }
    uint64_t q1 = fx_read_mem64(cpu, gate + 8);
    if (cpu->fault_pending) { cpu->fault_pending = 0; return -1; }
    uint64_t offset_lo = q0 & 0xFFFF;
    uint64_t type = (q0 >> 40) & 0xF;
    uint64_t present = (q0 >> 47) & 1;
    uint64_t offset_mid = (q0 >> 48) & 0xFFFF;
    uint64_t offset_hi = (uint32_t)(q1 >> 32);
    if (!present || (type != 0xE && type != 0xF)) return -1;
    uint64_t handler = offset_lo | (offset_mid << 16) | (offset_hi << 32);
    /* Same-privilege frame (no CPL change in the flat model): RFLAGS,
     * CS, RIP, then the error code at the lowest address, so [RSP]
     * is the error code and IRET pops RIP/CS/RFLAGS. */
    uint64_t rf = fx_build_rflags(cpu);
    cpu->regs[FX_RSP] -= 8;
    fx_write_mem64(cpu, cpu->regs[FX_RSP], rf);
    if (cpu->fault_pending) { cpu->fault_pending = 0; return -1; }
    cpu->regs[FX_RSP] -= 8;
    fx_write_mem64(cpu, cpu->regs[FX_RSP], cpu->cs);
    if (cpu->fault_pending) { cpu->fault_pending = 0; return -1; }
    cpu->regs[FX_RSP] -= 8;
    fx_write_mem64(cpu, cpu->regs[FX_RSP], fault_rip);
    if (cpu->fault_pending) { cpu->fault_pending = 0; return -1; }
    if (has_error_code) {
        cpu->regs[FX_RSP] -= 8;
        fx_write_mem64(cpu, cpu->regs[FX_RSP], error_code);
        if (cpu->fault_pending) { cpu->fault_pending = 0; return -1; }
    }
    if (type == 0xE) cpu->rflags &= ~FX_RFLAGS_IF; /* interrupt gate */
    cpu->rip = handler;
    return 0;
}

void fx_apic_tick(fx_cpu *cpu) {
    if (!cpu->apic_timer_armed) return;
    /* APIC enabled = APIC_BASE bit 11 AND SVR bit 8. */
    if (!((cpu->apic_base & (1ULL << 11)) && (cpu->apic_svr & (1ULL << 8))))
        return;
    if (cpu->apic_timer_current > 0) cpu->apic_timer_current--;
    if (cpu->apic_timer_current == 0) {
        /* The timer still counts when masked; it just does not raise. */
        if (!(cpu->apic_lvt_timer & (1ULL << 16))) cpu->apic_pending = 1;
        if (cpu->apic_timer_periodic)
            cpu->apic_timer_current = cpu->apic_timer_initial;
        else
            cpu->apic_timer_armed = 0;
    }
}

void fx_sti(fx_cpu *cpu) { cpu->rflags |= FX_RFLAGS_IF; }
void fx_cli(fx_cpu *cpu) { cpu->rflags &= ~FX_RFLAGS_IF; }

void fx_int(fx_cpu *cpu, int vector) {
    /* cpu->rip is the return address (the caller set it to pc_after). */
    if (fx_deliver_exception(cpu, vector, 0, 0, cpu->rip) != 0) {
        fx_log("fx86: INT 0x%x with no usable IDT -- halting\n", vector);
        cpu->halted = 1;
        cpu->exit_code = 0xFE;
    }
}

void fx_iret(fx_cpu *cpu) {
    uint64_t rip = fx_read_mem64(cpu, cpu->regs[FX_RSP]);
    if (cpu->fault_pending) goto fault;
    uint64_t cs = fx_read_mem64(cpu, cpu->regs[FX_RSP] + 8);
    if (cpu->fault_pending) goto fault;
    uint64_t rf = fx_read_mem64(cpu, cpu->regs[FX_RSP] + 16);
    if (cpu->fault_pending) goto fault;
    cpu->regs[FX_RSP] += 24;
    cpu->cs = cs;
    fx_restore_rflags(cpu, rf);
    cpu->rip = rip;
    return;
fault:
    cpu->fault_pending = 0;
    fx_log("fx86: IRET from an unmapped stack -- halting\n");
    cpu->halted = 1;
    cpu->exit_code = 0xFE;
}

/* ---- NZCV helpers (interpreter side) ------------------------------------ */
#define NZCV_N (1u << 31)
#define NZCV_Z (1u << 30)
#define NZCV_C (1u << 29)
#define NZCV_V (1u << 28)

static uint64_t mask_for(int size) { return size == 8 ? ~0ULL : 0xFFFFFFFFULL; }
static int signbit(uint64_t v, int size) { return size == 8 ? (v >> 63) & 1 : (v >> 31) & 1; }

static void set_nz(fx_cpu *cpu, uint64_t result, int size) {
    uint64_t m = mask_for(size);
    result &= m;
    cpu->nzcv &= ~(NZCV_N | NZCV_Z);
    if (result == 0) cpu->nzcv |= NZCV_Z;
    if (signbit(result, size)) cpu->nzcv |= NZCV_N;
}
static void flags_add(fx_cpu *cpu, uint64_t a, uint64_t b, uint64_t r, int size) {
    uint64_t m = mask_for(size);
    a &= m; b &= m; r &= m;
    set_nz(cpu, r, size);
    cpu->nzcv &= ~(NZCV_C | NZCV_V);
    __uint128_t full = (__uint128_t)a + b;
    if ((full >> (size * 8)) & 1) cpu->nzcv |= NZCV_C;
    /* signed overflow: sign(a)==sign(b) && sign(r)!=sign(a) */
    if (signbit(a, size) == signbit(b, size) &&
        signbit(r, size) != signbit(a, size))
        cpu->nzcv |= NZCV_V;
}
static void flags_sub(fx_cpu *cpu, uint64_t a, uint64_t b, uint64_t r, int size) {
    uint64_t m = mask_for(size);
    a &= m; b &= m; r &= m;
    set_nz(cpu, r, size);
    cpu->nzcv &= ~(NZCV_C | NZCV_V);
    if (a >= b) cpu->nzcv |= NZCV_C; /* ARM C = NOT borrow */
    if (signbit(a, size) != signbit(b, size) &&
        signbit(r, size) != signbit(a, size))
        cpu->nzcv |= NZCV_V;
}
static void flags_logic(fx_cpu *cpu, uint64_t r, int size) {
    set_nz(cpu, r, size);
    cpu->nzcv &= ~(NZCV_C | NZCV_V); /* x86 AND/OR/XOR/TEST clear CF and OF */
}
static void flags_incdec(fx_cpu *cpu, uint64_t old, uint64_t r, int size, int is_inc) {
    uint32_t c = cpu->nzcv & NZCV_C; /* INC/DEC preserve CF */
    set_nz(cpu, r, size);
    cpu->nzcv &= ~NZCV_V;
    cpu->nzcv |= c;
    if (is_inc) {
        if (signbit(old, size) == 0 && signbit(r, size) == 1 &&
            (old & mask_for(size)) == (mask_for(size) >> 1))
            cpu->nzcv |= NZCV_V;
    } else {
        if (signbit(old, size) == 1 && signbit(r, size) == 0 &&
            (old & mask_for(size)) == (1ULL << (size * 8 - 1)))
            cpu->nzcv |= NZCV_V;
    }
}

static void flags_imul(fx_cpu *cpu, uint64_t result, int size, int overflow) {
    set_nz(cpu, result, size);
    cpu->nzcv &= ~(NZCV_C | NZCV_V);
    if (overflow) cpu->nzcv |= NZCV_V;
    else cpu->nzcv |= NZCV_C; /* ARM C = NOT x86 CF; x86 CF = overflow */
}

static int cond_true(fx_cpu *cpu, int cc) {
    uint32_t f = (uint32_t)cpu->nzcv;
    int n = (f >> 31) & 1, z = (f >> 30) & 1, c = (f >> 29) & 1, v = (f >> 28) & 1;
    switch (cc) {
    case FX_CC_O:  return v;
    case FX_CC_NO: return !v;
    case FX_CC_B:  return !c;
    case FX_CC_AE: return c;
    case FX_CC_E:  return z;
    case FX_CC_NE: return !z;
    case FX_CC_BE: return !c || z;
    case FX_CC_A:  return c && !z;
    case FX_CC_S:  return n;
    case FX_CC_NS: return !n;
    case FX_CC_P:  return 0; /* parity not tracked in NZCV: never taken */
    case FX_CC_NP: return 1;
    case FX_CC_L:  return n != v;
    case FX_CC_GE: return n == v;
    case FX_CC_LE: return z || (n != v);
    case FX_CC_G:  return !z && (n == v);
    default: return 0;
    }
}

/* ---- guest syscalls ------------------------------------------------------- */
/* Guest uses the Linux x86_64 syscall ABI: rax = number, rdi/rsi/rdx args.
 * Implemented: 0 read (returns 0), 1 write (fd 1/2 -> host), 60 exit.
 * Anything else returns -ENOSYS in rax. The caller sets rip past the
 * syscall instruction. */
void fx_hostcall(fx_cpu *cpu) {
    if (cpu->trace)
        fx_log("  [hostcall] syscall %llu (rdi=0x%llx rsi=0x%llx rdx=0x%llx)\n",
               (unsigned long long)cpu->regs[FX_RAX],
               (unsigned long long)cpu->regs[FX_RDI],
               (unsigned long long)cpu->regs[FX_RSI],
               (unsigned long long)cpu->regs[FX_RDX]);
    uint64_t nr = cpu->regs[FX_RAX];
    uint64_t a0 = cpu->regs[FX_RDI];
    uint64_t a1 = cpu->regs[FX_RSI];
    uint64_t a2 = cpu->regs[FX_RDX];
    /* UEFI guest services (docs/WINDOWS.md Stage 1): the guest stubs
     * put a 0xE000-range id in RAX and SYSCALL into the host. */
    if (nr >= FX_UEFI_CALL_BASE && nr < FX_UEFI_CALL_BASE + 0x1000) {
        fx_uefi_hostcall(cpu, nr);
        /* A faulting guest pointer in a host-mediated call halts
         * (0xFE): the syscall already consumed its return address,
         * so there is no faulting instruction to re-execute. Direct
         * guest accesses deliver #PF instead (see fx_run). */
        if (cpu->fault_pending) {
            cpu->fault_pending = 0;
            cpu->halted = 1;
            cpu->exit_code = 0xFE;
        }
        return;
    }
    switch (nr) {
    case 60: /* exit */
        cpu->halted = 1;
        cpu->exit_code = a0 & 0xFF;
        cpu->regs[FX_RAX] = 0;
        break;
    case 1: { /* write */
        if (a0 != 1 && a0 != 2) {
            cpu->regs[FX_RAX] = (uint64_t)-9; /* -EBADF */
            break;
        }
        if (a1 + a2 < a1) {
            cpu->regs[FX_RAX] = (uint64_t)-14; /* -EFAULT */
            break;
        }
        /* Copy the guest buffer out via translating reads: it may
         * cross pages when paging is on, so a single host pointer
         * is not enough. */
        uint64_t done = 0, total = 0;
        char tmp[1024];
        while (done < a2 && !cpu->fault_pending) {
            uint64_t chunk = a2 - done;
            if (chunk > sizeof(tmp)) chunk = sizeof(tmp);
            int ok = 1;
            for (uint64_t i = 0; i < chunk; i++) {
                tmp[i] = (char)fx_read_mem8(cpu, a1 + done + i);
                if (cpu->fault_pending) { ok = 0; break; }
            }
            if (!ok) break;
            long n = 0;
            if (fx_plat && fx_plat->host_write)
                n = fx_plat->host_write((int)a0, tmp, (size_t)chunk);
            else n = (long)chunk;
            if (n < 0) break;
            total += (uint64_t)n;
            done += chunk;
            if ((uint64_t)n < chunk) break;
        }
        cpu->regs[FX_RAX] = cpu->fault_pending ? (uint64_t)-14 : total;
        break; }
    case 0: /* read: no input device in v1 */
        cpu->regs[FX_RAX] = 0;
        break;
    default:
        fx_log("fx86: unimplemented guest syscall %llu\n",
               (unsigned long long)nr);
        cpu->regs[FX_RAX] = (uint64_t)-38; /* -ENOSYS */
        break;
    }
    /* A faulting guest pointer in a host-mediated call halts (0xFE);
     * see the UEFI path above. */
    if (cpu->fault_pending) {
        cpu->fault_pending = 0;
        cpu->halted = 1;
        cpu->exit_code = 0xFE;
    }
}

/* ---- interpreter ---------------------------------------------------------- */
static uint64_t op_addr(fx_cpu *cpu, uint64_t insn_pc, const fx_operand *o) {
    if (o->rip_rel)
        return insn_pc + 0 + o->disp; /* caller passes pc AFTER the insn */
    if (o->base < 0 && o->index < 0)
        return (uint64_t)o->disp;
    uint64_t a = 0;
    if (o->base >= 0) a += cpu->regs[o->base];
    if (o->index >= 0) a += cpu->regs[o->index] * (uint64_t)o->scale;
    a += (uint64_t)o->disp;
    return a;
}

static uint64_t op_read(fx_cpu *cpu, uint64_t pc_after, const fx_operand *o, int size) {
    if (o->kind == FX_OP_REG) {
        uint64_t v = cpu->regs[o->reg];
        return size == 4 ? (v & 0xFFFFFFFFULL) : v;
    }
    if (o->kind == FX_OP_MEM) {
        uint64_t a = op_addr(cpu, pc_after, o);
        return size == 4 ? fx_read_mem32(cpu, a) : fx_read_mem64(cpu, a);
    }
    return o->imm; /* OP_IMM */
}

static void op_write(fx_cpu *cpu, uint64_t pc_after, const fx_operand *o,
                     int size, uint64_t v) {
    if (o->kind == FX_OP_REG) {
        if (size == 4) cpu->regs[o->reg] = v & 0xFFFFFFFFULL; /* zero-extend */
        else cpu->regs[o->reg] = v;
        return;
    }
    if (o->kind == FX_OP_MEM) {
        uint64_t a = op_addr(cpu, pc_after, o);
        if (size == 4) fx_write_mem32(cpu, a, (uint32_t)v);
        else fx_write_mem64(cpu, a, v);
    }
}

void fx_interp_one(fx_cpu *cpu) {
    fx_insn in;
    uint64_t pc = cpu->rip;
    int len = fx_decode(cpu, pc, &in);
    if (len == 0) {
        if (cpu->fault_pending) {
            /* Instruction fetch faulted: leave rip at pc; fx_run
             * delivers the #PF (the faulting instruction re-executes
             * after the handler returns). */
            fx_log("fx86: page fault at VA 0x%llx (#PF, code %d) -- delivering\n",
                   (unsigned long long)cpu->fault_addr, cpu->fault_code);
            return;
        }
        fx_log("fx86: cannot decode x86 at 0x%llx -- halting\n",
               (unsigned long long)pc);
        cpu->halted = 1;
        cpu->exit_code = 0xFD;
        return;
    }
    uint64_t next = pc + len;
    uint64_t m = mask_for(in.size);
    cpu->insns_interp++;
    if (cpu->trace) {
        fx_log("  [interp] 0x%llx: %s\n", (unsigned long long)pc, in.text);
    }
    switch (in.kind) {
    case FX_I_NOP:
        break;
    case FX_I_HLT:
        cpu->halted = 1;
        cpu->exit_code = 0;
        break;
    case FX_I_SYSCALL:
        cpu->rip = next;
        fx_hostcall(cpu);
        return;
    case FX_I_MOV: {
        uint64_t v = op_read(cpu, next, &in.src, in.size);
        op_write(cpu, next, &in.dst, in.size, v);
        break; }
    case FX_I_MOVSXD: {
        uint64_t v = op_read(cpu, next, &in.src, 4);
        int32_t s = (int32_t)v;
        cpu->regs[in.dst.reg] = (uint64_t)(int64_t)s;
        break; }
    case FX_I_MOVZX: {
        uint64_t v;
        if (in.src.kind == FX_OP_REG) {
            v = cpu->regs[in.src.reg] &
                ((in.src_size == 1) ? 0xFFULL : 0xFFFFULL);
        } else if (in.src.kind == FX_OP_MEM) {
            uint64_t a = op_addr(cpu, next, &in.src);
            v = 0;
            for (int i = 0; i < in.src_size; i++) {
                v |= (uint64_t)fx_read_mem8(cpu, a + i) << (8 * i);
                if (cpu->fault_pending) return;
            }
        } else {
            v = 0;
        }
        op_write(cpu, next, &in.dst, in.size, v);
        break; }
    case FX_I_IMUL: {
        int64_t a, b;
        if (in.size == 8) {
            a = in.has_imm ? (int64_t)op_read(cpu, next, &in.src, 8)
                           : (int64_t)op_read(cpu, next, &in.dst, 8);
            b = in.has_imm ? (int64_t)in.imm
                           : (int64_t)op_read(cpu, next, &in.src, 8);
            __int128 prod = (__int128)a * (__int128)b;
            uint64_t low = (uint64_t)prod;
            int overflow = (prod != (__int128)(int64_t)low);
            flags_imul(cpu, low, 8, overflow);
            cpu->regs[in.dst.reg] = low;
        } else {
            a = in.has_imm ? (int64_t)(int32_t)op_read(cpu, next, &in.src, 4)
                           : (int64_t)(int32_t)op_read(cpu, next, &in.dst, 4);
            b = in.has_imm ? (int64_t)(int32_t)in.imm
                           : (int64_t)(int32_t)op_read(cpu, next, &in.src, 4);
            __int128 prod = (__int128)a * (__int128)b;
            uint32_t low = (uint32_t)prod;
            int overflow = (prod != (__int128)(int32_t)low);
            flags_imul(cpu, low, 4, overflow);
            cpu->regs[in.dst.reg] = low; /* 32-bit write zero-extends */
        }
        break; }
    case FX_I_LEA: {
        uint64_t a = op_addr(cpu, next, &in.src);
        cpu->regs[in.dst.reg] = a;
        break; }
    case FX_I_ADD: case FX_I_SUB: case FX_I_CMP:
    case FX_I_AND: case FX_I_OR: case FX_I_XOR: case FX_I_TEST: {
        uint64_t a = op_read(cpu, next, &in.dst, in.size);
        uint64_t b = op_read(cpu, next, &in.src, in.size);
        uint64_t r = 0;
        if (in.kind == FX_I_ADD) { r = (a + b) & m; flags_add(cpu, a, b, r, in.size); }
        else if (in.kind == FX_I_SUB || in.kind == FX_I_CMP) {
            r = (a - b) & m; flags_sub(cpu, a, b, r, in.size);
        } else if (in.kind == FX_I_AND) { r = (a & b) & m; flags_logic(cpu, r, in.size); }
        else if (in.kind == FX_I_OR) { r = (a | b) & m; flags_logic(cpu, r, in.size); }
        else if (in.kind == FX_I_XOR) { r = (a ^ b) & m; flags_logic(cpu, r, in.size); }
        else { r = (a & b) & m; flags_logic(cpu, r, in.size); } /* TEST */
        if (in.kind != FX_I_CMP && in.kind != FX_I_TEST)
            op_write(cpu, next, &in.dst, in.size, r);
        break; }
    case FX_I_INC: case FX_I_DEC: {
        uint64_t a = op_read(cpu, next, &in.dst, in.size);
        uint64_t r = (in.kind == FX_I_INC ? a + 1 : a - 1) & m;
        flags_incdec(cpu, a, r, in.size, in.kind == FX_I_INC);
        op_write(cpu, next, &in.dst, in.size, r);
        break; }
    case FX_I_SHL: case FX_I_SHR: case FX_I_SAR: {
        uint64_t a = op_read(cpu, next, &in.dst, in.size);
        uint64_t sh = (in.src.kind == FX_OP_IMM) ? in.src.imm
                                                  : (cpu->regs[FX_RCX] & 0xFF);
        if (in.size == 8) sh &= 63; else sh &= 31;
        uint64_t r = a;
        uint32_t old_c = cpu->nzcv & NZCV_C;
        if (sh) {
            if (in.kind == FX_I_SHL) {
                cpu->nzcv &= ~NZCV_C;
                if (in.size == 8) { if ((a >> (64 - sh)) & 1) cpu->nzcv |= NZCV_C; }
                else { if ((a >> (32 - sh)) & 1) cpu->nzcv |= NZCV_C; }
                r = (a << sh) & m;
            } else if (in.kind == FX_I_SHR) {
                cpu->nzcv &= ~NZCV_C;
                if ((a >> (sh - 1)) & 1) cpu->nzcv |= NZCV_C;
                r = (a >> sh) & m;
            } else {
                int64_t s = (in.size == 8) ? (int64_t)a : (int64_t)(int32_t)a;
                cpu->nzcv &= ~NZCV_C;
                if ((a >> (sh - 1)) & 1) cpu->nzcv |= NZCV_C;
                r = (uint64_t)(s >> sh) & m;
            }
            set_nz(cpu, r, in.size);
        }
        (void)old_c;
        op_write(cpu, next, &in.dst, in.size, r);
        break; }
    case FX_I_PUSH: {
        uint64_t v = (in.dst.kind == FX_OP_IMM) ? in.dst.imm
                     : op_read(cpu, next, &in.dst, 8);
        cpu->regs[FX_RSP] -= 8;
        fx_write_mem64(cpu, cpu->regs[FX_RSP], v);
        /* Undo the RSP decrement on a fault so the retry is clean. */
        if (cpu->fault_pending) cpu->regs[FX_RSP] += 8;
        break; }
    case FX_I_POP: {
        uint64_t v = fx_read_mem64(cpu, cpu->regs[FX_RSP]);
        if (cpu->fault_pending) break; /* retry without moving RSP */
        cpu->regs[FX_RSP] += 8;
        op_write(cpu, next, &in.dst, 8, v);
        break; }
    case FX_I_JMP:
        if (in.dst.kind == FX_OP_REG) next = cpu->regs[in.dst.reg];
        else if (in.dst.kind == FX_OP_MEM) next = op_read(cpu, next, &in.dst, 8);
        else next = in.target;
        break;
    case FX_I_JCC:
        if (cond_true(cpu, in.cc)) next = in.target;
        break;
    case FX_I_CALL: {
        uint64_t target = (in.dst.kind == FX_OP_REG) ? cpu->regs[in.dst.reg]
                          : (in.dst.kind == FX_OP_MEM)
                              ? op_read(cpu, next, &in.dst, 8)
                              : in.target;
        cpu->regs[FX_RSP] -= 8;
        fx_write_mem64(cpu, cpu->regs[FX_RSP], next);
        if (cpu->fault_pending) { cpu->regs[FX_RSP] += 8; break; }
        next = target;
        break; }
    case FX_I_RET:
        next = fx_read_mem64(cpu, cpu->regs[FX_RSP]);
        if (cpu->fault_pending) break; /* retry without moving RSP */
        cpu->regs[FX_RSP] += 8;
        break;
    /* ---- privileged instructions (Stage 2) ---- */
    case FX_I_MOV_CR_TO: {
        uint64_t v = cpu->regs[in.src.reg];
        if (in.size == 4) v &= 0xFFFFFFFFULL;
        fx_cr_write(cpu, in.cr, v);
        break; }
    case FX_I_MOV_CR_FROM:
        fx_cr_read(cpu, in.cr, in.dst.reg, in.size);
        break;
    case FX_I_WRMSR: fx_wrmsr(cpu); break;
    case FX_I_RDMSR: fx_rdmsr(cpu); break;
    case FX_I_CLTS: fx_clts(cpu); break;
    case FX_I_LGDT: fx_lgdt(cpu, op_addr(cpu, next, &in.dst)); break;
    case FX_I_LIDT: fx_lidt(cpu, op_addr(cpu, next, &in.dst)); break;
    case FX_I_INVLPG: fx_invlpg(cpu, op_addr(cpu, next, &in.dst)); break;
    case FX_I_SMSW:
        if (in.dst.kind == FX_OP_REG) fx_smsw(cpu, 0, in.dst.reg);
        else fx_smsw(cpu, 1, op_addr(cpu, next, &in.dst));
        break;
    case FX_I_LMSW:
        if (in.dst.kind == FX_OP_REG) fx_lmsw(cpu, 0, in.dst.reg);
        else fx_lmsw(cpu, 1, op_addr(cpu, next, &in.dst));
        break;
    /* ---- interrupts (Stage 3) ---- */
    case FX_I_STI: fx_sti(cpu); break;
    case FX_I_CLI: fx_cli(cpu); break;
    case FX_I_INT:
        cpu->rip = next; /* return address for the handler */
        fx_int(cpu, (int)in.imm);
        return;
    case FX_I_IRET:
        fx_iret(cpu);
        return;
    default:
        fx_log("fx86: interpreter has no handler for %s -- halting\n", in.text);
        cpu->halted = 1;
        cpu->exit_code = 0xFC;
        return;
    }
    if (cpu->fault_pending) {
        /* A memory access faulted part-way through this instruction:
         * leave rip at pc so the instruction re-executes after fx_run
         * delivers the #PF. (Stack ops already undid their RSP
         * change above, so the retry is clean.) */
        cpu->rip = pc;
        return;
    }
    cpu->rip = next;
}

/* ---- translation cache ----------------------------------------------------- */
static fx_block *cache_lookup(fx_cpu *cpu, uint64_t rip) {
    fx_block *b = cpu->cache[(rip >> 4) & 1023];
    while (b) {
        if (b->guest_rip == rip) return b;
        b = b->next;
    }
    return NULL;
}

void fx_cache_free(fx_cpu *cpu) {
    for (int i = 0; i < 1024; i++) {
        fx_block *b = cpu->cache[i];
        while (b) { fx_block *n = b->next; free(b); b = n; }
        cpu->cache[i] = NULL;
    }
}

void fx_dump_arm(fx_cpu *cpu, FILE *f) {
    for (int i = 0; i < 1024; i++) {
        for (fx_block *b = cpu->cache[i]; b; b = b->next) {
            fwrite(b->code, 4, b->code_words, f);
        }
    }
}

#ifdef __aarch64__
/* Assembly trampoline (trampoline.S): saves host callee-saved registers,
 * calls the generated block with x0 = cpu*, returns next RIP in x0. */
extern uint64_t fx_trampoline(fx_cpu *cpu, void *code);
#endif

/* Run a PE file as a UEFI application: load it, build the guest UEFI
 * environment, hand it (ImageHandle, SystemTable) in RCX/RDX, and run
 * until it returns (via the HLT sentinel pushed as its return address)
 * or exits. Returns the guest exit code (0 = EFI_SUCCESS). */
uint64_t fx_run_pe(fx_cpu *cpu, const uint8_t *pe, size_t len) {
    uint64_t entry = 0;
    if (fx_pe_load(cpu, pe, len, FX_LOAD_ADDR, &entry) != 0) {
        cpu->halted = 1;
        cpu->exit_code = 0xFD;
        return 0xFD;
    }
    fx_uefi_guest_init(cpu);
    cpu->regs[FX_RCX] = 0x1000; /* fake ImageHandle */
    cpu->regs[FX_RDX] = FX_GUEST_SYSTAB;
    cpu->regs[FX_RSP] -= 8;
    fx_write_mem64(cpu, cpu->regs[FX_RSP], FX_GUEST_STUB_BASE);
    return fx_run(cpu, entry);
}

/* ---- dispatcher: the translator stays resident ---------------------------- */
uint64_t fx_run(fx_cpu *cpu, uint64_t entry) {
    cpu->rip = entry;
    /* NOTE: RSP is NOT reset here. fx_cpu_init sets it to FX_STACK_TOP,
     * and the PE path pushes a return address onto the stack before
     * calling fx_run -- resetting RSP would discard it. */
    uint64_t guard = 0;
    while (!cpu->halted) {
        if (++guard > 50000000ULL) {
            fx_log("fx86: runaway guard tripped at rip 0x%llx\n",
                   (unsigned long long)cpu->rip);
            cpu->halted = 1;
            cpu->exit_code = 0xFB;
            break;
        }
        /* (1) A #PF from the previous block / interpreter step: deliver
         * it through the guest IDT (CR2 = the faulting address), or
         * halt (0xFE) if the guest has not set up an IDT. The fault
         * has priority over a pending interrupt. */
        if (cpu->fault_pending) {
            cpu->fault_pending = 0;
            cpu->cr2 = cpu->fault_addr;
            if (fx_deliver_exception(cpu, 14, (uint64_t)cpu->fault_code,
                                     1, cpu->rip) != 0) {
                cpu->halted = 1;
                cpu->exit_code = 0xFE;
            }
            continue;
        }
        /* (2) Local APIC timer tick, then a pending timer interrupt
         * delivered at this block boundary if IF is set. */
        fx_apic_tick(cpu);
        if ((cpu->rflags & FX_RFLAGS_IF) && cpu->apic_pending) {
            cpu->apic_pending = 0;
            if (fx_deliver_exception(cpu, cpu->apic_timer_vector,
                                     0, 0, cpu->rip) != 0)
                fx_log("fx86: timer interrupt dropped (no usable IDT)\n");
            continue;
        }
        fx_block *b = cache_lookup(cpu, cpu->rip);
        if (!b) {
            b = fx_translate(cpu, cpu->rip);
            if (b) {
                int slot = (b->guest_rip >> 4) & 1023;
                b->next = cpu->cache[slot];
                cpu->cache[slot] = b;
            }
        }
#ifdef __aarch64__
        if (b) {
            uint64_t next = fx_trampoline(cpu, b->code);
            if (cpu->trace)
                fx_log("  [block-ret] next=0x%llx halted=%llu\n",
                       (unsigned long long)next,
                       (unsigned long long)cpu->halted);
            cpu->rip = next;
            cpu->blocks_run++;
            /* A CR write inside the block may have changed the
             * VA->PA mapping: flush the cache now, between blocks
             * (never while a block is executing). */
            if (cpu->flush_cache) { fx_cache_free(cpu); cpu->flush_cache = 0; }
            continue;
        }
#else
        (void)b;
#endif
        fx_interp_one(cpu);
        if (cpu->flush_cache) { fx_cache_free(cpu); cpu->flush_cache = 0; }
    }
    return cpu->exit_code;
}
