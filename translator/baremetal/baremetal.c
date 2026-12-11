/* Bare-metal AArch64 harness for fx86: no OS, no libc.
 * QEMU: qemu-system-aarch64 -machine virt -cpu cortex-a57 \
 *       -m 256 -nographic -kernel baremetal/fx86_kernel.elf
 * Output goes to the PL011 UART (serial). Runs all four x86 test
 * programs through the translator and prints PASS/FAIL per test.
 * This is the "semi-boot" proof: the translator boots with the
 * machine and stays resident while x86 code runs on ARM64. */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "fx86.h"

/* ---- minimal libc replacements (freestanding, no libc linked) ---------- */
void *memset(void *d, int c, size_t n) {
    uint8_t *p = (uint8_t *)d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}
void *memcpy(void *d, const void *s, size_t n) {
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    while (n--) *dp++ = *sp++;
    return d;
}
void *memmove(void *d, const void *s, size_t n) {
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    if (dp <= sp) { while (n--) *dp++ = *sp++; }
    else { dp += n; sp += n; while (n--) *--dp = *--sp; }
    return d;
}

static uint8_t heap_pool[256 * 1024];
static size_t heap_off;
void *malloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (heap_off + n > sizeof(heap_pool)) return 0;
    void *p = heap_pool + heap_off;
    heap_off += n;
    return p;
}
void free(void *p) { (void)p; /* bump allocator: no free */ }

/* Minimal vsnprintf: %s %c %d %u %x %llx %llu %%, width ignored. */
static void out_num(char *out, size_t *pos, size_t max, uint64_t v, int base,
                    int neg) {
    char tmp[32];
    int i = 0;
    if (v == 0) tmp[i++] = '0';
    while (v) {
        int d = (int)(v % (uint64_t)base);
        tmp[i++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        v /= (uint64_t)base;
    }
    if (neg && *pos < max) out[(*pos)++] = '-';
    while (i > 0 && *pos < max) out[(*pos)++] = tmp[--i];
}
int vsnprintf(char *out, size_t max, const char *fmt, va_list ap) {
    size_t pos = 0;
    if (max == 0) return 0;
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            if (pos < max - 1) out[pos++] = *p;
            continue;
        }
        p++;
        int ll = 0;
        while (*p == 'l') { ll++; p++; }
        switch (*p) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s && pos < max - 1) out[pos++] = *s++;
            break; }
        case 'c': {
            int c = va_arg(ap, int);
            if (pos < max - 1) out[pos++] = (char)c;
            break; }
        case 'd': case 'i': {
            int64_t v = ll ? va_arg(ap, int64_t) : va_arg(ap, int);
            if (v < 0) out_num(out, &pos, max - 1, (uint64_t)(-v), 10, 1);
            else out_num(out, &pos, max - 1, (uint64_t)v, 10, 0);
            break; }
        case 'u': {
            uint64_t v = ll ? va_arg(ap, uint64_t) : va_arg(ap, unsigned);
            out_num(out, &pos, max - 1, v, 10, 0);
            break; }
        case 'x': {
            uint64_t v = ll ? va_arg(ap, uint64_t) : va_arg(ap, unsigned);
            out_num(out, &pos, max - 1, v, 16, 0);
            break; }
        case '%':
            if (pos < max - 1) out[pos++] = '%';
            break;
        default:
            break;
        }
    }
    out[pos] = 0;
    return (int)pos;
}

/* stdio stubs used by the shared core when built freestanding. */
static void uart_puts(const char *s);
int snprintf(char *out, size_t max, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(out, max, fmt, ap);
    va_end(ap);
    return r;
}
int __snprintf_chk(char *out, size_t max, int flag, size_t os, const char *fmt, ...) {
    (void)flag; (void)os;
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(out, max, fmt, ap);
    va_end(ap);
    return r;
}
int __vsnprintf_chk(char *out, size_t max, int flag, size_t os, const char *fmt, va_list ap) {
    (void)flag; (void)os;
    return vsnprintf(out, max, fmt, ap);
}
size_t fwrite(const void *p, size_t sz, size_t n, FILE *f) {
    (void)p; (void)sz; (void)n; (void)f;
    return 0; /* fx_dump_arm is never used on bare metal */
}
FILE *stdout; /* referenced by core.c's fx_log fallback; never used here */
int fputs(const char *s, FILE *f) {
    (void)f;
    uart_puts(s);
    return 0;
}

/* ---- UART (PL011 on QEMU virt) ------------------------------------------ */
#define UART_BASE 0x09000000u
static volatile uint32_t *uart_dr = (volatile uint32_t *)(UART_BASE + 0x00);
static volatile uint32_t *uart_fr = (volatile uint32_t *)(UART_BASE + 0x18);

static void uart_putch(int c) {
    if (c == '\n') uart_putch('\r');
    while (*uart_fr & (1u << 5)) { /* TXFF: wait */ }
    *uart_dr = (uint32_t)c;
}
static void uart_puts(const char *s) {
    while (*s) uart_putch((unsigned char)*s++);
}

/* ---- platform hooks ------------------------------------------------------ */
static uint8_t exec_pool[256 * 1024];
static size_t exec_off;
static void *bm_alloc_exec(size_t bytes) {
    bytes = (bytes + 4095) & ~(size_t)4095;
    if (exec_off + bytes > sizeof(exec_pool)) return 0;
    void *p = exec_pool + exec_off;
    exec_off += bytes;
    return p;
}
static void bm_flush_icache(void *addr, size_t bytes) {
    (void)bytes;
    __asm__ volatile("dsb sy\n\t"
                     "ic iallu\n\t"
                     "dsb sy\n\t"
                     "isb\n\t" ::: "memory");
    (void)addr;
}
static long bm_host_write(int fd, const void *buf, size_t n) {
    (void)fd;
    const char *p = (const char *)buf;
    for (size_t i = 0; i < n; i++) uart_putch((unsigned char)p[i]);
    return (long)n;
}
static const fx_platform bm_plat = {
    .puts = uart_puts,
    .putch = uart_putch,
    .alloc_exec = bm_alloc_exec,
    .flush_icache = bm_flush_icache,
    .host_write = bm_host_write,
};

/* ---- embedded x86 test programs (generated headers) ---------------------- */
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

void baremetal_main(void) {
    fx_plat = &bm_plat;
    uart_puts("\nfx86 bare-metal boot: translator resident, no OS\n");
    uart_puts("fx86: ARM64 host (QEMU virt, cortex-a57), x86_64 guest\n");
    int fails = 0;
    for (unsigned t = 0; t < sizeof(tests) / sizeof(tests[0]); t++) {
        uart_puts("fx86: starting test\n");
        memset(guest_mem, 0, sizeof(guest_mem));
        fx_cpu cpu;
        fx_cpu_init(&cpu, guest_mem, sizeof(guest_mem));
        cpu.trace = 0; /* trace off: isolate execution from logging */
        exec_off = 0; /* fresh translation cache per test */
        heap_off = 0;
        uart_puts("fx86: calling fx_run\n");
        uint64_t code;
        if (tests[t].pe) code = fx_run_pe(&cpu, tests[t].bin, tests[t].len);
        else {
            memcpy(guest_mem + FX_LOAD_ADDR, tests[t].bin, tests[t].len);
            code = fx_run(&cpu, FX_LOAD_ADDR);
        }
        uart_puts("fx86: fx_run returned\n");
        fx_cache_free(&cpu);
        char line[160];
        /* small snprintf via vsnprintf through a helper */
        if (code == tests[t].expect) {
            uart_puts("PASS ");
        } else {
            uart_puts("FAIL ");
            fails++;
        }
        uart_puts(tests[t].name);
        uart_puts(" -> exit ");
        /* print exit code in decimal */
        char num[24];
        int i = 0;
        uint64_t v = code;
        if (v == 0) num[i++] = '0';
        else {
            char rev[24]; int j = 0;
            while (v) { rev[j++] = (char)('0' + v % 10); v /= 10; }
            while (j) num[i++] = rev[--j];
        }
        num[i] = 0;
        uart_puts(num);
        uart_puts(" (expected ");
        v = tests[t].expect; i = 0;
        if (v == 0) num[i++] = '0';
        else {
            char rev[24]; int j = 0;
            while (v) { rev[j++] = (char)('0' + v % 10); v /= 10; }
            while (j) num[i++] = rev[--j];
        }
        num[i] = 0;
        uart_puts(num);
        uart_puts("), blocks ");
        v = cpu.blocks_run; i = 0;
        if (v == 0) num[i++] = '0';
        else {
            char rev[24]; int j = 0;
            while (v) { rev[j++] = (char)('0' + v % 10); v /= 10; }
            while (j) num[i++] = rev[--j];
        }
        num[i] = 0;
        uart_puts(num);
        uart_puts(", interp ");
        v = cpu.insns_interp; i = 0;
        if (v == 0) num[i++] = '0';
        else {
            char rev[24]; int j = 0;
            while (v) { rev[j++] = (char)('0' + v % 10); v /= 10; }
            while (j) num[i++] = rev[--j];
        }
        num[i] = 0;
        uart_puts(num);
        uart_puts("\n");
        (void)line;
    }
    if (fails == 0) uart_puts("fx86 bare-metal: ALL TESTS PASSED\n");
    else uart_puts("fx86 bare-metal: SOME TESTS FAILED\n");
    for (;;) { __asm__ volatile("wfi"); }
}
