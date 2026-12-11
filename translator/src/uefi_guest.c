/* fx86 guest UEFI environment: the EFI System Table and protocol
 * tables a guest x86_64 PE application (e.g. a UEFI bootloader)
 * expects, backed by host implementations. See docs/WINDOWS.md
 * Stage 1.
 *
 * How a guest call reaches the host: every function pointer in the
 * guest tables points at a tiny guest stub:
 *     mov $service-id, %rax; syscall; ret
 * The SYSCALL path (already in the translator) calls fx_hostcall,
 * which dispatches 0xE000-range ids here. Guest args arrive in the
 * Microsoft x64 ABI registers (RCX/RDX/R8/R9, 5th+ arg on the
 * guest stack at [RSP+40] when the syscall runs). The return
 * status goes back in RAX; all other guest registers are
 * preserved by the stub + block machinery. */
#include "fx86.h"

#define FX_EFI_INVALID_PARAMETER 0x8000000000000002ULL

/* Guest addresses of the tables (see fx86.h for the layout). */
#define SYSTAB   FX_GUEST_SYSTAB
#define CONOUT   0x8100
#define CONIN    0x8180
#define BOOTSERV 0x8200
#define RUNTSERV 0x8400
#define VENDOR   0x8500

/* Stub indices (address = 0x9010 + index*16). */
#define STUB_UNSUPPORTED 0
#define STUB_OUTPUT_STRING 1
#define STUB_ALLOCATE_PAGES 2
#define STUB_FREE_PAGES 3
#define STUB_GET_MEMORY_MAP 4
#define STUB_ALLOCATE_POOL 5
#define STUB_FREE_POOL 6
#define STUB_EXIT_BOOT_SERVICES 7
#define STUB_STALL 8
#define STUB_COPY_MEM 9
#define STUB_SET_MEM 10
#define STUB_CALC_CRC32 11
#define STUB_CLEAR_SCREEN 12

static uint64_t stub_addr(int idx) {
    return (uint64_t)(FX_GUEST_STUB_BASE + 0x10 + idx * 16);
}

/* ---- guest-memory writers (bounds-checked, silent on OOB) ------------- */
static void g_wr64(fx_cpu *cpu, uint64_t a, uint64_t v) {
    if (a + 8 > cpu->mem_size) return;
    for (int i = 0; i < 8; i++) cpu->mem[a + i] = (uint8_t)(v >> (8 * i));
}
static void g_wr32(fx_cpu *cpu, uint64_t a, uint32_t v) {
    if (a + 4 > cpu->mem_size) return;
    for (int i = 0; i < 4; i++) cpu->mem[a + i] = (uint8_t)(v >> (8 * i));
}
static void g_wr16(fx_cpu *cpu, uint64_t a, uint16_t v) {
    if (a + 2 > cpu->mem_size) return;
    cpu->mem[a] = (uint8_t)v; cpu->mem[a + 1] = (uint8_t)(v >> 8);
}

/* ---- guest-memory readers (0 on OOB; callers validate pointers) ------ */
static uint64_t g_rd64(fx_cpu *cpu, uint64_t a) {
    if (a + 8 > cpu->mem_size) return 0;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)cpu->mem[a + i] << (8 * i);
    return v;
}
/* Bump allocator: cursor lives in guest RAM so it resets with the guest. */
static uint64_t bump_alloc(fx_cpu *cpu, uint64_t size, uint64_t align) {
    uint64_t cur = g_rd64(cpu, FX_GUEST_HEAP_PTR);
    if (cur < FX_GUEST_HEAP_BASE) cur = FX_GUEST_HEAP_BASE;
    cur = (cur + align - 1) & ~(align - 1);
    if (cur + size > cpu->mem_size || cur + size < cur) return 0;
    g_wr64(cpu, FX_GUEST_HEAP_PTR, cur + size);
    return cur;
}

void fx_uefi_hostcall(fx_cpu *cpu, uint64_t service) {
    uint64_t a0 = cpu->regs[FX_RCX];
    uint64_t a1 = cpu->regs[FX_RDX];
    uint64_t a2 = cpu->regs[FX_R8];
    uint64_t a3 = cpu->regs[FX_R9];
    uint64_t status = FX_EFI_SUCCESS;
    if (cpu->trace)
        fx_log("  [uefi-svc] 0x%llx (rcx=0x%llx rdx=0x%llx r8=0x%llx r9=0x%llx)\n",
               (unsigned long long)service, (unsigned long long)a0,
               (unsigned long long)a1, (unsigned long long)a2,
               (unsigned long long)a3);
    switch (service) {
    case FX_UEFI_OUTPUT_STRING: {
        /* OutputString(This, CHAR16 *String). The string pointer is a
         * guest VA: read it through the translating accessor so the
         * service still works after the guest enables paging. */
        char buf[512];
        size_t n = 0;
        for (size_t i = 0; i < 511; i++) {
            uint16_t ch = fx_read_mem16(cpu, a1 + i * 2);
            if (cpu->fault_pending) return;
            if (ch == 0) break;
            buf[n++] = (ch < 0x80) ? (char)ch : '?';
        }
        buf[n] = 0;
        if (fx_plat && fx_plat->puts) fx_plat->puts(buf);
        break; }
    case FX_UEFI_ALLOCATE_PAGES: {
        /* AllocatePages(Type, MemoryType, Pages, Memory**). */
        uint64_t addr = bump_alloc(cpu, a2 * 4096, 4096);
        if (!addr) { status = FX_EFI_OUT_OF_RESOURCES; break; }
        fx_write_mem64(cpu, a3, addr);
        if (cpu->fault_pending) return;
        break; }
    case FX_UEFI_FREE_PAGES:
    case FX_UEFI_FREE_POOL:
        break; /* bump allocator never frees */
    case FX_UEFI_GET_MEMORY_MAP: {
        /* GetMemoryMap(MapSize*, Map, MapKey*, DescSize*, DescVersion*).
         * 5th arg (DescVersion pointer) is on the guest stack: the
         * caller put it at [RSP+32] before CALL, so it sits at
         * [RSP+40] when the syscall runs (CALL pushed 8 bytes). */
        uint64_t need = 40; /* one EFI_MEMORY_DESCRIPTOR */
        uint64_t have = fx_read_mem64(cpu, a0);
        if (cpu->fault_pending) return;
        if (have < need) {
            fx_write_mem64(cpu, a0, need);
            status = FX_EFI_BUFFER_TOO_SMALL;
            break;
        }
        uint64_t ver_ptr = fx_read_mem64(cpu, cpu->regs[FX_RSP] + 40);
        if (cpu->fault_pending) return;
        fx_write_mem32(cpu, a1 + 0, 7); /* EfiConventionalMemory */
        fx_write_mem32(cpu, a1 + 4, 0);
        fx_write_mem64(cpu, a1 + 8, 0); /* PhysicalStart */
        fx_write_mem64(cpu, a1 + 16, 0); /* VirtualStart */
        fx_write_mem64(cpu, a1 + 24, cpu->mem_size / 4096); /* NumberOfPages */
        fx_write_mem64(cpu, a1 + 32, 0xF); /* Attribute */
        fx_write_mem64(cpu, a0, need);
        fx_write_mem64(cpu, a2, 0xF86); /* MapKey */
        fx_write_mem64(cpu, a3, 40); /* DescriptorSize */
        fx_write_mem32(cpu, ver_ptr, 1);
        if (cpu->fault_pending) return;
        break; }
    case FX_UEFI_ALLOCATE_POOL: {
        /* AllocatePool(PoolType, Size, Buffer**). */
        uint64_t addr = bump_alloc(cpu, a1, 8);
        if (!addr) { status = FX_EFI_OUT_OF_RESOURCES; break; }
        fx_write_mem64(cpu, a2, addr);
        if (cpu->fault_pending) return;
        break; }
    case FX_UEFI_EXIT_BOOT_SERVICES:
    case FX_UEFI_STALL:
    case FX_UEFI_CLEAR_SCREEN:
        break; /* no-op: success */
    case FX_UEFI_COPY_MEM: {
        /* CopyMem(Destination, Source, Length). Byte-wise through
         * the translating accessors: the range may cross pages. */
        if (a0 <= a1) {
            for (uint64_t i = 0; i < a2; i++) {
                uint8_t b = fx_read_mem8(cpu, a1 + i);
                if (cpu->fault_pending) return;
                fx_write_mem8(cpu, a0 + i, b);
                if (cpu->fault_pending) return;
            }
        } else {
            for (uint64_t i = a2; i > 0; i--) {
                uint8_t b = fx_read_mem8(cpu, a1 + i - 1);
                if (cpu->fault_pending) return;
                fx_write_mem8(cpu, a0 + i - 1, b);
                if (cpu->fault_pending) return;
            }
        }
        break; }
    case FX_UEFI_SET_MEM: {
        /* SetMem(Buffer, Value, Size). */
        for (uint64_t i = 0; i < a2; i++) {
            fx_write_mem8(cpu, a0 + i, (uint8_t)a1);
            if (cpu->fault_pending) return;
        }
        break; }
    case FX_UEFI_CALC_CRC32: {
        /* CalculateCrc32(Data, Length, Crc32*). */
        uint32_t crc = 0xFFFFFFFFu;
        for (uint64_t i = 0; i < a1; i++) {
            uint8_t b = fx_read_mem8(cpu, a0 + i);
            if (cpu->fault_pending) return;
            crc ^= b;
            for (int k = 0; k < 8; k++)
                crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
        fx_write_mem32(cpu, a2, ~crc);
        if (cpu->fault_pending) return;
        break; }
    default:
        status = FX_EFI_UNSUPPORTED;
        break;
    }
    cpu->regs[FX_RAX] = status;
}

void fx_uefi_guest_init(fx_cpu *cpu) {
    uint64_t unsup = stub_addr(STUB_UNSUPPORTED);
    /* Service stubs: [0x9000] is the HLT return sentinel; each stub
     * is `mov $id, %rax; syscall; ret` (10 bytes, 16-byte stride). */
    cpu->mem[FX_GUEST_STUB_BASE] = 0xF4; /* hlt */
    static const struct { int idx; uint64_t id; } stubs[] = {
        { STUB_UNSUPPORTED, FX_UEFI_UNSUPPORTED },
        { STUB_OUTPUT_STRING, FX_UEFI_OUTPUT_STRING },
        { STUB_ALLOCATE_PAGES, FX_UEFI_ALLOCATE_PAGES },
        { STUB_FREE_PAGES, FX_UEFI_FREE_PAGES },
        { STUB_GET_MEMORY_MAP, FX_UEFI_GET_MEMORY_MAP },
        { STUB_ALLOCATE_POOL, FX_UEFI_ALLOCATE_POOL },
        { STUB_FREE_POOL, FX_UEFI_FREE_POOL },
        { STUB_EXIT_BOOT_SERVICES, FX_UEFI_EXIT_BOOT_SERVICES },
        { STUB_STALL, FX_UEFI_STALL },
        { STUB_COPY_MEM, FX_UEFI_COPY_MEM },
        { STUB_SET_MEM, FX_UEFI_SET_MEM },
        { STUB_CALC_CRC32, FX_UEFI_CALC_CRC32 },
        { STUB_CLEAR_SCREEN, FX_UEFI_CLEAR_SCREEN },
    };
    for (size_t i = 0; i < sizeof(stubs) / sizeof(stubs[0]); i++) {
        uint64_t a = stub_addr(stubs[i].idx);
        uint32_t id = (uint32_t)stubs[i].id;
        cpu->mem[a + 0] = 0x48; cpu->mem[a + 1] = 0xC7; cpu->mem[a + 2] = 0xC0;
        cpu->mem[a + 3] = (uint8_t)id; cpu->mem[a + 4] = (uint8_t)(id >> 8);
        cpu->mem[a + 5] = (uint8_t)(id >> 16); cpu->mem[a + 6] = (uint8_t)(id >> 24);
        cpu->mem[a + 7] = 0x0F; cpu->mem[a + 8] = 0x05; cpu->mem[a + 9] = 0xC3;
    }
    /* Firmware vendor string "fx86" in UTF-16. */
    g_wr16(cpu, VENDOR + 0, 'f'); g_wr16(cpu, VENDOR + 2, 'x');
    g_wr16(cpu, VENDOR + 4, '8'); g_wr16(cpu, VENDOR + 6, '6');
    g_wr16(cpu, VENDOR + 8, 0);
    /* Heap cursor. */
    g_wr64(cpu, FX_GUEST_HEAP_PTR, FX_GUEST_HEAP_BASE);
    /* ConOut protocol: only OutputString and ClearScreen are real. */
    g_wr64(cpu, CONOUT + 0, unsup); /* Reset */
    g_wr64(cpu, CONOUT + 8, stub_addr(STUB_OUTPUT_STRING));
    g_wr64(cpu, CONOUT + 16, unsup); /* TestString */
    g_wr64(cpu, CONOUT + 24, unsup); /* QueryMode */
    g_wr64(cpu, CONOUT + 32, unsup); /* SetMode */
    g_wr64(cpu, CONOUT + 40, unsup); /* SetAttribute */
    g_wr64(cpu, CONOUT + 48, stub_addr(STUB_CLEAR_SCREEN));
    /* ConIn: present but all-unsupported (guest does not use it). */
    for (int i = 0; i < 5; i++) g_wr64(cpu, CONIN + i * 8, unsup);
    /* BootServices. */
    g_wr64(cpu, BOOTSERV + 0, 0x56524553544F4F42ULL); /* "BOOTSERV" */
    g_wr32(cpu, BOOTSERV + 8, 0x00020000); /* Revision */
    g_wr32(cpu, BOOTSERV + 12, 376); /* HeaderSize */
    g_wr32(cpu, BOOTSERV + 16, 0); /* CRC32 (not computed) */
    g_wr32(cpu, BOOTSERV + 20, 0);
    for (int i = 24; i < 376; i += 8) g_wr64(cpu, BOOTSERV + i, unsup);
    g_wr64(cpu, BOOTSERV + 40, stub_addr(STUB_ALLOCATE_PAGES));
    g_wr64(cpu, BOOTSERV + 48, stub_addr(STUB_FREE_PAGES));
    g_wr64(cpu, BOOTSERV + 56, stub_addr(STUB_GET_MEMORY_MAP));
    g_wr64(cpu, BOOTSERV + 64, stub_addr(STUB_ALLOCATE_POOL));
    g_wr64(cpu, BOOTSERV + 72, stub_addr(STUB_FREE_POOL));
    g_wr64(cpu, BOOTSERV + 232, stub_addr(STUB_EXIT_BOOT_SERVICES));
    g_wr64(cpu, BOOTSERV + 248, stub_addr(STUB_STALL));
    g_wr64(cpu, BOOTSERV + 344, stub_addr(STUB_CALC_CRC32));
    g_wr64(cpu, BOOTSERV + 352, stub_addr(STUB_COPY_MEM));
    g_wr64(cpu, BOOTSERV + 360, stub_addr(STUB_SET_MEM));
    /* RuntimeServices: all unsupported. */
    g_wr64(cpu, RUNTSERV + 0, 0x56524553544E5552ULL); /* "RUNT SERV" */
    g_wr32(cpu, RUNTSERV + 8, 0x00020000);
    g_wr32(cpu, RUNTSERV + 12, 136);
    g_wr32(cpu, RUNTSERV + 16, 0);
    g_wr32(cpu, RUNTSERV + 20, 0);
    for (int i = 24; i < 136; i += 8) g_wr64(cpu, RUNTSERV + i, unsup);
    /* System Table. */
    g_wr64(cpu, SYSTAB + 0, 0x5453595320494245ULL); /* "IBI SYST" */
    g_wr32(cpu, SYSTAB + 8, 0x00020000); /* Revision */
    g_wr32(cpu, SYSTAB + 12, 120); /* HeaderSize */
    g_wr32(cpu, SYSTAB + 16, 0); /* CRC32 (not computed) */
    g_wr32(cpu, SYSTAB + 20, 0);
    g_wr64(cpu, SYSTAB + 24, VENDOR);
    g_wr32(cpu, SYSTAB + 32, 1); /* FirmwareRevision */
    g_wr32(cpu, SYSTAB + 36, 0);
    g_wr64(cpu, SYSTAB + 40, 0); /* ConsoleInHandle */
    g_wr64(cpu, SYSTAB + 48, CONIN);
    g_wr64(cpu, SYSTAB + 56, 0); /* ConsoleOutHandle */
    g_wr64(cpu, SYSTAB + 64, CONOUT);
    g_wr64(cpu, SYSTAB + 72, 0); /* StandardErrorHandle */
    g_wr64(cpu, SYSTAB + 80, CONOUT); /* StdErr */
    g_wr64(cpu, SYSTAB + 88, RUNTSERV);
    g_wr64(cpu, SYSTAB + 96, BOOTSERV);
    g_wr64(cpu, SYSTAB + 104, 0); /* NumberOfTableEntries */
    g_wr64(cpu, SYSTAB + 112, 0); /* ConfigurationTable */
}
