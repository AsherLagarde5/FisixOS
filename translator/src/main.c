/* fx86 Linux harness: load a flat x86_64 binary, run it under the
 * translator, print the translation log and the final guest state.
 *
 * Usage: fx86 [--trace] [--dump-arm FILE] <x86 flat binary>
 * On an AArch64 host the translated blocks execute natively; on any
 * other host (e.g. x86_64) the same translator runs, its ARM64 output
 * is logged/dumped, and execution falls back to the interpreter.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fx86.h"

static void plat_puts(const char *s) { fputs(s, stdout); fflush(stdout); }
static void plat_putch(int c) { putchar(c); fflush(stdout); }

static void *plat_alloc_exec(size_t bytes) {
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return NULL;
    return p;
}

static void plat_flush_icache(void *addr, size_t bytes) {
#ifdef __aarch64__
    __builtin___clear_cache((char *)addr, (char *)addr + bytes);
#else
    (void)addr; (void)bytes;
#endif
}

static long plat_host_write(int fd, const void *buf, size_t n) {
    ssize_t r;
    do { r = write(fd, buf, n); } while (r < 0 && errno == EINTR);
    return (long)r;
}

static const fx_platform linux_plat = {
    .puts = plat_puts,
    .putch = plat_putch,
    .alloc_exec = plat_alloc_exec,
    .flush_icache = plat_flush_icache,
    .host_write = plat_host_write,
};

static const char *reg_names[16] = {
    "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"
};

int main(int argc, char **argv) {
    const char *path = NULL;
    const char *dump_path = NULL;
    int trace = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--trace") == 0) trace = 1;
        else if (strcmp(argv[i], "--dump-arm") == 0 && i + 1 < argc)
            dump_path = argv[++i];
        else if (argv[i][0] != '-') path = argv[i];
        else { fprintf(stderr, "unknown option: %s\n", argv[i]); return 2; }
    }
    if (!path) {
        fprintf(stderr,
            "usage: fx86 [--trace] [--dump-arm FILE] <x86 flat binary>\n");
        return 2;
    }

    fx_plat = &linux_plat;

    int fd = open(path, O_RDONLY);
    if (fd < 0) { perror("open"); return 1; }
    struct stat st;
    if (fstat(fd, &st) != 0) { perror("fstat"); return 1; }
    if (st.st_size <= 0 || st.st_size > (off_t)(FX_MEM_SIZE - FX_LOAD_ADDR)) {
        fprintf(stderr, "fx86: bad test size %lld\n", (long long)st.st_size);
        return 1;
    }

    static uint8_t mem[FX_MEM_SIZE];
    memset(mem, 0, sizeof(mem));
    /* Read the file into a HOST-side buffer, not guest RAM: a PE file
     * is loaded by fx_pe_load, which zeroes the guest image area
     * before copying sections out of the file -- if the file itself
     * sat in guest RAM, the loader would erase its own source. */
    uint8_t *filebuf = (uint8_t *)malloc((size_t)st.st_size);
    if (!filebuf) { perror("malloc"); return 1; }
    ssize_t got = 0;
    while (got < st.st_size) {
        ssize_t n = read(fd, filebuf + got, st.st_size - got);
        if (n <= 0) { perror("read"); return 1; }
        got += n;
    }
    close(fd);

    fx_cpu cpu;
    fx_cpu_init(&cpu, mem, sizeof(mem));
    cpu.trace = trace;

    fx_log("fx86: translator resident -- x86_64 guest, ARM64 host\n");
    fx_log("fx86: loaded %lld bytes of x86 code at guest 0x%x\n",
           (long long)st.st_size, FX_LOAD_ADDR);
#ifdef __aarch64__
    fx_log("fx86: host is AArch64 -- translated blocks execute natively\n");
#else
    fx_log("fx86: host is NOT AArch64 -- translating + logging ARM64, "
           "executing via interpreter fallback\n");
#endif
    fx_log("fx86: --- guest run begins (translator in the middle) ---\n");
    uint64_t code;
    if (st.st_size >= 2 && filebuf[0] == 'M' && filebuf[1] == 'Z') {
        /* PE file: run it as a UEFI application (docs/WINDOWS.md). */
        fx_log("fx86: PE file detected -- running as a UEFI application\n");
        code = fx_run_pe(&cpu, filebuf, (size_t)st.st_size);
    } else {
        memcpy(mem + FX_LOAD_ADDR, filebuf, (size_t)st.st_size);
        code = fx_run(&cpu, FX_LOAD_ADDR);
    }
    fx_log("fx86: --- guest run ends ---\n");
    fx_log("fx86: exit code %llu, blocks run %llu, insns translated %llu, "
           "insns interpreted %llu\n",
           (unsigned long long)code,
           (unsigned long long)cpu.blocks_run,
           (unsigned long long)cpu.insns_translated,
           (unsigned long long)cpu.insns_interp);
    for (int r = 0; r < 16; r++)
        fx_log("fx86: %s = 0x%016llx\n", reg_names[r],
               (unsigned long long)cpu.regs[r]);
    fx_log("fx86: rip = 0x%llx nzcv = 0x%08x\n",
           (unsigned long long)cpu.rip, (unsigned)(cpu.nzcv >> 28) & 0xF);

    if (dump_path) {
        FILE *f = fopen(dump_path, "wb");
        if (!f) { perror("fopen dump"); return 1; }
        fx_dump_arm(&cpu, f);
        fclose(f);
        fx_log("fx86: ARM64 code dumped to %s\n", dump_path);
    }
    fx_cache_free(&cpu);
    return (int)(code & 0xFF);
}
