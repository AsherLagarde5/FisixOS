/* fx86 UEFI application: boots from the ISO's EFI system partition,
 * loads the translator first, and runs the x86 test programs on the
 * ARM64 host -- the "semi-boot off an ISO" path. Prints through the
 * UEFI console (serial under QEMU -nographic). Returns EFI_SUCCESS;
 * the firmware then returns to the boot menu / shell. */
#include <stdint.h>
#include <stddef.h>
#include "uefi.h"
#include "mini_stdio.h"
#include "fx86.h"

static EFI_SYSTEM_TABLE *ST;
static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut;

static void uefi_puts(const char *s) {
    if (!ConOut) return;
    CHAR16 buf[512];
    size_t i = 0;
    while (s[i]) {
        size_t j = 0;
        while (s[i] && j < 510) {
            char c = s[i++];
            if (c == '\n') { buf[j++] = '\r'; buf[j++] = '\n'; }
            else buf[j++] = (CHAR16)(unsigned char)c;
        }
        buf[j] = 0;
        ConOut->OutputString(ConOut, buf);
    }
}
static void uefi_putch(int c) {
    char b[2] = { (char)c, 0 };
    uefi_puts(b);
}

/* Translated code lives in EfiLoaderCode pages (executable on AArch64). */
static uint8_t *exec_base;
static size_t exec_off;
static const size_t EXEC_PAGES = 64; /* 256 KiB */
static void *uefi_alloc_exec(size_t bytes) {
    bytes = (bytes + 4095) & ~(size_t)4095;
    if (!exec_base) {
        EFI_PHYSICAL_ADDRESS addr = 0;
        EFI_STATUS st = ST->BootServices->AllocatePages(
            AllocateAnyPages, EfiLoaderCode, EXEC_PAGES, &addr);
        if (st != EFI_SUCCESS || !addr) return 0;
        exec_base = (uint8_t *)(uintptr_t)addr;
        exec_off = 0;
    }
    if (exec_off + bytes > EXEC_PAGES * 4096) return 0;
    void *p = exec_base + exec_off;
    exec_off += bytes;
    return p;
}
static void uefi_flush_icache(void *addr, size_t bytes) {
    (void)addr; (void)bytes;
    __asm__ volatile("dsb sy\n\t"
                     "ic iallu\n\t"
                     "dsb sy\n\t"
                     "isb\n\t" ::: "memory");
}
static long uefi_host_write(int fd, const void *buf, size_t n) {
    (void)fd;
    const char *p = (const char *)buf;
    for (size_t i = 0; i < n; i++) uefi_putch((unsigned char)p[i]);
    return (long)n;
}
static const fx_platform uefi_plat = {
    .puts = uefi_puts,
    .putch = uefi_putch,
    .alloc_exec = uefi_alloc_exec,
    .flush_icache = uefi_flush_icache,
    .host_write = uefi_host_write,
};

#include "test1_bin.h"
#include "test2_bin.h"
#include "test3_bin.h"
#include "test4_bin.h"
#include "test5_bin.h"
#include "test6_bin.h"
#include "test7_bin.h"
#include "test8_bin.h"
#include "test9_bin.h"
#include "test10_bin.h"

static uint8_t guest_mem[FX_MEM_SIZE];

struct test_case {
    const char *name;
    const uint8_t *bin;
    unsigned int len;
    uint64_t expect;
    int pe; /* 1 = PE file, run via fx_run_pe */
};
static const struct test_case tests[] = {
    { "test1_sum (1+...+10)", test1_sum_bin, test1_sum_bin_len, 55, 0 },
    { "test2_hello (write+exit)", test2_hello_bin, test2_hello_bin_len, 42, 0 },
    { "test3_call (call/ret/stack)", test3_call_bin, test3_call_bin_len, 42, 0 },
    { "test4_logic (alu/sib/movsxd)", test4_logic_bin, test4_logic_bin_len, 50, 0 },
    { "test5_imul_movzx (imul/movzx)", test5_imul_movzx_bin, test5_imul_movzx_bin_len, 77, 0 },
    { "test6_pe (UEFI PE app)", test6_pe_bin, test6_pe_bin_len, 0, 1 },
    { "test7_paging (guest paging)", test7_paging_bin, test7_paging_bin_len, 88, 0 },
    { "test8_pagefault (#PF on unmapped VA)", test8_pagefault_bin, test8_pagefault_bin_len, 254, 0 },
    { "test9_timer (IDT + APIC timer + STI)", test9_timer_bin, test9_timer_bin_len, 89, 0 },
    { "test10_pf (demand-paging #PF handler)", test10_pf_bin, test10_pf_bin_len, 90, 0 },
};

static void put_dec(uint64_t v) {
    char rev[24]; int j = 0;
    if (v == 0) { uefi_putch('0'); return; }
    while (v) { rev[j++] = (char)('0' + v % 10); v /= 10; }
    while (j) uefi_putch(rev[--j]);
}

EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    (void)ImageHandle;
    ST = SystemTable;
    ConOut = SystemTable->ConOut;
    mini_puts_hook = uefi_puts;
    fx_plat = &uefi_plat;

    uefi_puts("\r\nfx86 UEFI boot: translator resident, booted from ISO\r\n");
    uefi_puts("fx86: ARM64 host (UEFI), x86_64 guest\r\n");
    int fails = 0;
    for (unsigned t = 0; t < sizeof(tests) / sizeof(tests[0]); t++) {
        memset(guest_mem, 0, sizeof(guest_mem));
        fx_cpu cpu;
        fx_cpu_init(&cpu, guest_mem, sizeof(guest_mem));
        cpu.trace = 0;
        exec_off = 0;
        uint64_t code;
        if (tests[t].pe) code = fx_run_pe(&cpu, tests[t].bin, tests[t].len);
        else {
            memcpy(guest_mem + FX_LOAD_ADDR, tests[t].bin, tests[t].len);
            code = fx_run(&cpu, FX_LOAD_ADDR);
        }
        fx_cache_free(&cpu);
        if (code == tests[t].expect) uefi_puts("PASS ");
        else { uefi_puts("FAIL "); fails++; }
        uefi_puts(tests[t].name);
        uefi_puts(" -> exit ");
        put_dec(code);
        uefi_puts(" (expected ");
        put_dec(tests[t].expect);
        uefi_puts("), blocks ");
        put_dec(cpu.blocks_run);
        uefi_puts(", interp ");
        put_dec(cpu.insns_interp);
        uefi_puts("\r\n");
    }
    if (fails == 0) uefi_puts("fx86 UEFI: ALL TESTS PASSED\r\n");
    else uefi_puts("fx86 UEFI: SOME TESTS FAILED\r\n");
    return EFI_SUCCESS;
}
