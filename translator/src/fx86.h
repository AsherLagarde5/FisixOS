/*
 * fx86.h - FisixOS x86_64 -> ARM64 dynamic translator (fx86)
 *
 * Separate module: ~/workspace/fisixos/translator/
 * NOT part of the main FisixOS x86 kernel. GPLv2 (see LICENSE).
 * Original code written for FisixOS. No third-party code is copied
 * into the core; QEMU TCG / Box64 are cited in ATTRIBUTION.md only
 * as prior art / inspiration for the approach.
 *
 * Approach (honest summary): dynamic binary translation (DBT) of
 * x86_64 basic blocks to native AArch64 machine code, held in a
 * translation cache and executed directly, with a C interpreter as
 * the fallback for any instruction the translator does not cover.
 * The translator stays resident for the whole run: every x86
 * instruction passes through it (translated block, or interpreter).
 */
#ifndef FX86_H
#define FX86_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* x86 register numbers (encoding order). */
enum {
    FX_RAX = 0, FX_RCX = 1, FX_RDX = 2, FX_RBX = 3,
    FX_RSP = 4, FX_RBP = 5, FX_RSI = 6, FX_RDI = 7,
    FX_R8 = 8, FX_R9 = 9, FX_R10 = 10, FX_R11 = 11,
    FX_R12 = 12, FX_R13 = 13, FX_R14 = 14, FX_R15 = 15
};

/* x86 flag bits (EFLAGS layout). */
#define FX_CF  (1u << 0)
#define FX_PF  (1u << 2)
#define FX_AF  (1u << 4)
#define FX_ZF  (1u << 6)
#define FX_SF  (1u << 7)
#define FX_RFLAGS_IF (1ULL << 9)  /* interrupt-enable flag */
#define FX_OF  (1u << 11)

/* Guest memory layout (flat, identity-mapped: guest addr == offset). */
#define FX_MEM_SIZE   (1u << 20)   /* 1 MiB guest RAM */
#define FX_LOAD_ADDR  0x10000      /* test programs are loaded here */
#define FX_STACK_TOP  0x80000      /* initial RSP */

/* Guest UEFI environment (docs/WINDOWS.md Stage 1): the guest-visible
 * EFI System Table and friends live below the load address, the
 * service stubs above it. The heap cursor lives in guest RAM at
 * FX_GUEST_HEAP_PTR so it resets with the guest (no host state). */
#define FX_GUEST_SYSTAB   0x8000   /* guest EFI_SYSTEM_TABLE */
#define FX_GUEST_STUB_BASE 0x9000  /* [0x9000] = HLT return sentinel;
                                      stubs at 0x9010 + i*16 */
#define FX_GUEST_HEAP_PTR  0x8F00  /* qword: next free heap byte */
#define FX_GUEST_HEAP_BASE 0x40000 /* bump-allocator heap start */

/* UEFI service ids: guest stubs do `mov $id, %rax; syscall; ret` and
 * fx_hostcall dispatches 0xE000..0xEFFF to fx_uefi_hostcall. Linux
 * syscalls (0/1/60) never collide with this range. */
#define FX_UEFI_CALL_BASE  0xE000
#define FX_UEFI_UNSUPPORTED 0xE0FF
#define FX_UEFI_OUTPUT_STRING 0xE001
#define FX_UEFI_ALLOCATE_PAGES 0xE002
#define FX_UEFI_FREE_PAGES 0xE003
#define FX_UEFI_GET_MEMORY_MAP 0xE004
#define FX_UEFI_ALLOCATE_POOL 0xE005
#define FX_UEFI_FREE_POOL 0xE006
#define FX_UEFI_EXIT_BOOT_SERVICES 0xE007
#define FX_UEFI_STALL 0xE008
#define FX_UEFI_COPY_MEM 0xE009
#define FX_UEFI_SET_MEM 0xE00A
#define FX_UEFI_CALC_CRC32 0xE00B
#define FX_UEFI_CLEAR_SCREEN 0xE00C

/* EFI status codes (64-bit, high bit set = error). */
#define FX_EFI_SUCCESS 0ULL
#define FX_EFI_UNSUPPORTED 0x8000000000000003ULL
#define FX_EFI_BUFFER_TOO_SMALL 0x8000000000000005ULL
#define FX_EFI_OUT_OF_RESOURCES 0x8000000000000009ULL

/* ---- platform hooks (supplied by the harness: Linux / UEFI / bare metal) -- */
typedef struct fx_platform {
    /* Print a NUL-terminated string (no formatting). */
    void (*puts)(const char *s);
    /* Print one character. */
    void (*putch)(int c);
    /* Allocate executable memory for translated code. Returns NULL on failure. */
    void *(*alloc_exec)(size_t bytes);
    /* Flush the instruction cache for a just-written code range. */
    void (*flush_icache)(void *addr, size_t bytes);
    /* Host write() used by the guest syscall handler (fd 1/2 only). */
    long (*host_write)(int fd, const void *buf, size_t n);
} fx_platform;

extern const fx_platform *fx_plat;

/* printf-style logging through the platform hook (Linux: vprintf). */
void fx_log(const char *fmt, ...);

/* ---- CPU state ---------------------------------------------------------- */
typedef struct fx_block fx_block;

typedef struct fx_cpu {
    uint64_t regs[16];      /* offset 0   */
    uint64_t rip;           /* offset 128 */
    uint64_t nzcv;          /* offset 136, ARM NZCV raw bits 31:28.
                               Canonical flag store for BOTH the
                               translator (MSR/MRS NZCV) and the
                               interpreter (which computes N/Z/C/V in
                               ARM terms; see core.c). */
    uint64_t halted;        /* offset 144 */
    uint64_t exit_code;     /* offset 152 */
    uint8_t *mem;           /* offset 160, host pointer to guest RAM */
    size_t    mem_size;     /* offset 168 */
    int       trace;        /* log every translated block / interp step */
    uint64_t  blocks_run;   /* translated blocks executed */
    uint64_t  insns_interp; /* instructions run by the interpreter */
    uint64_t  insns_translated; /* instructions emitted into ARM64 code */
    fx_block *cache[1024];  /* translation cache, hashed by RIP */
    /* ---- paging state (docs/WINDOWS.md Stage 2) ---- */
    uint64_t cr0, cr2, cr3, cr4, cr8; /* control registers */
    uint64_t efer;          /* IA32_EFER MSR (0xC0000080) */
    uint64_t gdtr_base, idtr_base;
    uint16_t gdtr_limit, idtr_limit;
    int paging;             /* CR0.PG: guest virtual addresses are live */
    int flush_cache;        /* set by CR writes: flush cache between blocks */
    uint64_t fault_addr;    /* last page-fault VA (also CR2) */
    int fault_code;         /* 0 = none; bit0 = P (present), bit1 = W (write) */
    int fault_pending;      /* a #PF is waiting to be delivered (Stage 3):
                               set by the walker/accessors, consumed by
                               fx_run, which delivers it via the IDT or
                               halts (0xFE) if no IDT is set up */
    struct { uint64_t va_page; uint64_t pa_page; uint8_t valid; } tlb[64];
    /* ---- interrupt state (docs/WINDOWS.md Stage 3) ---- */
    uint64_t rflags;        /* EFLAGS bits NOT in nzcv: IF (bit 9) + bit 1.
                               CF/ZF/SF/OF live in cpu->nzcv (ARM terms). */
    uint64_t cs;            /* guest CS selector pushed in the frame (0x10) */
    /* Local APIC timer (MSR-programmed; MMIO at 0xFEE00000 is NOT done):
       the guest writes IA32_APIC_BASE / SVR / LVT Timer / Timer Initial
       Count / Timer Divide via WRMSR; fx_apic_tick counts it down once
       per fx_run iteration and raises apic_pending on expiry. */
    uint64_t apic_base;     /* IA32_APIC_BASE (0x1B), bit 11 = APIC enable */
    uint64_t apic_svr;      /* Spurious Interrupt Vector Reg (0x80F) */
    uint64_t apic_lvt_timer;/* LVT Timer Reg (0x832): vector, mask, mode */
    uint32_t apic_timer_initial; /* Timer Initial Count (0x838) */
    uint32_t apic_timer_current; /* Timer Current Count (0x839) */
    uint32_t apic_timer_divide;  /* Timer Divide Config (0x83E) */
    int apic_pending;       /* a timer interrupt is waiting for delivery */
    int apic_timer_vector;  /* vector from LVT Timer bits 0-7 */
    int apic_timer_periodic;/* LVT Timer bit 17 */
    int apic_timer_armed;   /* initial count written and non-zero */
} fx_cpu;

#define FX_OFF_REGS      0
#define FX_OFF_RIP       128
#define FX_OFF_NZCV      136
#define FX_OFF_HALTED    144
#define FX_OFF_EXITCODE  152
#define FX_OFF_MEM       160

void fx_cpu_init(fx_cpu *cpu, uint8_t *mem, size_t mem_size);
uint64_t fx_read_mem64(fx_cpu *cpu, uint64_t addr);
uint32_t fx_read_mem32(fx_cpu *cpu, uint64_t addr);
uint16_t fx_read_mem16(fx_cpu *cpu, uint64_t addr);
uint8_t fx_read_mem8(fx_cpu *cpu, uint64_t addr);
void fx_write_mem64(fx_cpu *cpu, uint64_t addr, uint64_t v);
void fx_write_mem32(fx_cpu *cpu, uint64_t addr, uint32_t v);
void fx_write_mem16(fx_cpu *cpu, uint64_t addr, uint16_t v);
void fx_write_mem8(fx_cpu *cpu, uint64_t addr, uint8_t v);

/* Guest paging (docs/WINDOWS.md Stage 2): translate a guest virtual
 * address to a guest physical address. Returns 0 on success
 * (*pa_out = physical), -1 on fault (sets fault_addr/fault_code and
 * fault_pending; the caller must NOT halt -- fx_run delivers the #PF).
 * VA == PA when paging is off. Large pages (2 MiB / 1 GiB) are
 * translated but not TLB-cached. */
int fx_translate_addr(fx_cpu *cpu, uint64_t va, int is_write, uint64_t *pa_out);
/* Translate a VA to a host pointer into cpu->mem (for generated code).
 * Returns 0 on fault (fault_pending is set; fx_run delivers the #PF). */
uint64_t fx_translate_host(fx_cpu *cpu, uint64_t va, int is_write);

/* Control-register / MSR / descriptor-table ops (Stage 2), shared by
 * the interpreter and the translator's host-call path. */
void fx_cr_write(fx_cpu *cpu, int cr, uint64_t value);
void fx_cr_read(fx_cpu *cpu, int cr, int dst_reg, int size);
void fx_wrmsr(fx_cpu *cpu);
void fx_rdmsr(fx_cpu *cpu);
void fx_clts(fx_cpu *cpu);
void fx_lgdt(fx_cpu *cpu, uint64_t va);
void fx_lidt(fx_cpu *cpu, uint64_t va);
void fx_invlpg(fx_cpu *cpu, uint64_t va);
void fx_smsw(fx_cpu *cpu, int is_mem, uint64_t reg_or_va);
void fx_lmsw(fx_cpu *cpu, int is_mem, uint64_t reg_or_va);

/* Flags are stored canonically as ARM NZCV (see fx_cpu.nzcv); there is
 * no x86-EFLAGS copy to convert. The interrupt flag lives separately
 * in cpu->rflags (FX_RFLAGS_IF). */

/* ---- interrupts / exceptions (docs/WINDOWS.md Stage 3) ------------------ */
/* Deliver an exception or interrupt through the guest IDT: read the
 * 16-byte gate at IDTR + vector*16, push the frame (RFLAGS, CS, RIP,
 * plus the error code first when has_error_code) onto the guest stack,
 * clear IF for an interrupt gate (type 0xE), and set RIP to the
 * handler. fault_rip is the RIP to push (the faulting instruction for
 * an exception, the next instruction for an interrupt). Returns 0 on
 * success, -1 if there is no usable IDT (no LIDT yet, gate not
 * present, wrong gate type, or the IDT/stack read faulted) -- the
 * caller halts in that case. */
int fx_deliver_exception(fx_cpu *cpu, int vector, uint64_t error_code,
                         int has_error_code, uint64_t fault_rip);
/* Count the local APIC timer down one step; raise apic_pending when it
 * reaches zero (reloads if periodic). Called once per fx_run iteration. */
void fx_apic_tick(fx_cpu *cpu);
/* Interrupt-flag ops and software interrupts, for the interpreter and
 * the translator's host-call path. fx_int delivers `vector` with the
 * return RIP taken from cpu->rip (the caller sets it to pc_after). */
void fx_sti(fx_cpu *cpu);
void fx_cli(fx_cpu *cpu);
void fx_int(fx_cpu *cpu, int vector);
void fx_iret(fx_cpu *cpu);
/* Build a guest-visible RFLAGS from ARM NZCV + the IF bit (CF is
 * approximate after SUB/CMP: ARM C = NOT x86 CF there), and restore
 * NZCV + IF from a popped RFLAGS. */
uint64_t fx_build_rflags(fx_cpu *cpu);
void fx_restore_rflags(fx_cpu *cpu, uint64_t f);

/* ---- decoder ------------------------------------------------------------ */
typedef enum {
    FX_OP_NONE = 0, FX_OP_REG, FX_OP_MEM, FX_OP_IMM
} fx_op_kind;

typedef struct {
    fx_op_kind kind;
    int reg;        /* OP_REG: register number */
    int base;       /* OP_MEM: base register, -1 = none */
    int index;      /* OP_MEM: index register, -1 = none */
    int scale;      /* OP_MEM: 1,2,4,8 */
    int64_t disp;   /* OP_MEM: displacement */
    int rip_rel;    /* OP_MEM: disp is RIP-relative */
    uint64_t imm;   /* OP_IMM: value */
} fx_operand;

typedef enum {
    FX_I_UNKNOWN = 0,
    FX_I_MOV, FX_I_ADD, FX_I_SUB, FX_I_CMP, FX_I_TEST,
    FX_I_AND, FX_I_OR, FX_I_XOR, FX_I_INC, FX_I_DEC,
    FX_I_SHL, FX_I_SHR, FX_I_SAR, FX_I_LEA, FX_I_MOVSXD,
    FX_I_MOVZX, FX_I_IMUL,
    FX_I_PUSH, FX_I_POP, FX_I_JMP, FX_I_JCC, FX_I_CALL,
    FX_I_RET, FX_I_NOP, FX_I_HLT, FX_I_SYSCALL,
    FX_I_MOV_CR_TO, FX_I_MOV_CR_FROM, FX_I_WRMSR, FX_I_RDMSR,
    FX_I_CLTS, FX_I_LGDT, FX_I_LIDT, FX_I_INVLPG, FX_I_SMSW, FX_I_LMSW,
    FX_I_STI, FX_I_CLI, FX_I_INT, FX_I_IRET
} fx_ikind;

/* x86 condition codes for Jcc (low nibble of 0x70 / 0x0F 0x80 opcodes). */
enum {
    FX_CC_O = 0, FX_CC_NO = 1, FX_CC_B = 2, FX_CC_AE = 3,
    FX_CC_E = 4, FX_CC_NE = 5, FX_CC_BE = 6, FX_CC_A = 7,
    FX_CC_S = 8, FX_CC_NS = 9, FX_CC_P = 10, FX_CC_NP = 11,
    FX_CC_L = 12, FX_CC_GE = 13, FX_CC_LE = 14, FX_CC_G = 15
};

typedef struct {
    uint8_t bytes[15];
    int len;
    fx_ikind kind;
    int cc;                 /* for Jcc */
    int size;               /* operand size in bytes: 4 or 8 */
    int src_size;           /* MOVZX source size in bytes: 1 or 2 (else = size) */
    uint64_t imm;           /* IMUL immediate (sign-extended), when has_imm */
    int has_imm;            /* IMUL 0x69/0x6B three-operand form */
    fx_operand dst, src;    /* dst = first operand, src = second */
    int cr;                 /* MOV CR: control-register number (0/2/3/4/8) */
    uint64_t target;        /* resolved target for JMP/Jcc/CALL (rel) */
    char text[128];         /* human-readable disassembly for the log */
} fx_insn;

/* Decode one instruction at guest address `rip`. Returns length, or 0 if
 * the bytes are not a recognised instruction. Fills `out` (kind UNKNOWN,
 * len 0 on failure). Never reads past the end of guest memory. */
int fx_decode(fx_cpu *cpu, uint64_t rip, fx_insn *out);
const char *fx_reg_name(int reg);
int fx_cc_name(int cc, char *buf, size_t n);

/* ---- ARM64 code emitter -------------------------------------------------- */
typedef struct {
    uint32_t *buf;          /* emitted words */
    size_t cap;             /* capacity in words */
    size_t len;             /* used words */
    int labels[64];         /* label id -> word offset, -1 = undefined */
    int next_label;         /* next label id to hand out (per block) */
    struct { int pos; int label; int cond; } fix[256]; /* branch fixups */
    int nfix;
} fx_emit;

void fx_emit_init(fx_emit *e, uint32_t *buf, size_t cap_words);
void fx_emit_resolve(fx_emit *e);   /* patch all recorded branch fixups */
uint32_t fx_arm_reg_for_x86(int x86reg); /* AArch64 register holding x86 reg */

/* ---- translator ---------------------------------------------------------- */
struct fx_block {
    uint64_t guest_rip;     /* x86 address this block translates */
    uint32_t *code;         /* emitted AArch64 code */
    size_t code_words;
    size_t code_bytes;
    int n_insns;            /* x86 instructions translated in this block */
    fx_block *next;         /* hash-chain link */
};

/* Translate the basic block starting at `rip`. Returns NULL if the first
 * instruction is not translatable (caller should interpret one step). */
fx_block *fx_translate(fx_cpu *cpu, uint64_t rip);

/* Execute one instruction with the interpreter (fallback path). */
void fx_interp_one(fx_cpu *cpu);

/* Guest syscall handler (invoked by translated code and by the interpreter). */
void fx_hostcall(fx_cpu *cpu);

/* UEFI guest services (docs/WINDOWS.md Stage 1): build the guest-visible
 * EFI System Table + protocol tables + service stubs in guest RAM, and
 * dispatch a UEFI service call (RAX = 0xE000-range id, MS x64 ABI args
 * in RCX/RDX/R8/R9, 5th+ arg on the guest stack). */
void fx_uefi_guest_init(fx_cpu *cpu);
void fx_uefi_hostcall(fx_cpu *cpu, uint64_t service);

/* PE32+ loader (docs/WINDOWS.md Stage 1): load an x86_64 PE file into
 * guest RAM at `load_base`, apply base relocations, return 0 and set
 * *entry_out to the entry point, or -1 (with a log line) on error. */
int fx_pe_load(fx_cpu *cpu, const uint8_t *pe, size_t len,
               uint64_t load_base, uint64_t *entry_out);

/* Run a PE file as a UEFI application (see core.c). */
uint64_t fx_run_pe(fx_cpu *cpu, const uint8_t *pe, size_t len);

/* Run the guest until HLT / exit syscall / error. Returns guest exit code. */
uint64_t fx_run(fx_cpu *cpu, uint64_t entry);

/* Free all cached translated blocks. */
void fx_cache_free(fx_cpu *cpu);

/* Dump every cached block's ARM64 bytes (for host-side objdump checks). */
void fx_dump_arm(fx_cpu *cpu, FILE *f);

#ifdef __cplusplus
}
#endif
#endif /* FX86_H */
