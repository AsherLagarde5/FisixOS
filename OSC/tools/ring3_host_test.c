/* ring3_host_test.c - host test for the FisixOS ring-3 work.
 *
 * Links the REAL kernel/drivers/ring3.c + linux_syscall.c +
 * deb.c on the host, against a simulated RAM buffer (128 MiB at
 * fake physical 0x1000000) and stub hardware (see
 * tools/ring3_host_stubs.c). What it proves, without QEMU:
 *   1. the frame allocator hands out in-range, distinct frames
 *      and reuses freed ones;
 *   2. the real page-table code identity-maps, maps/unmaps user
 *      pages, splits a 2 MiB page when a user mapping lands in
 *      the 2 MiB region, and translates back;
 *   3. the real ELF loader loads the real static hello from
 *      tools/test-fisixapp.deb into user pages: entry point,
 *      segment bytes, zeroed .bss, and a correct Linux initial
 *      stack (argc/argv/auxv);
 *   4. the real Linux syscall dispatcher, driven with the exact
 *      syscall sequence the static hello makes on Linux (taken
 *      from `strace` of that same binary: brk, arch_prctl
 *      SET_FS, set_tid_address, set_robust_list, rseq,
 *      prlimit64, readlinkat /proc/self/exe, getrandom, brk,
 *      mprotect, write, exit_group), produces the exact output
 *      "STATIC HELLO\n" and exit code 0;
 *   5. mmap/munmap (anonymous, MAP_FIXED, file-backed, partial
 *      unmaps), openat/read/fstat/lseek/close,
 *      getuid/getpid/uname/clock_gettime, and the -ENOSYS /
 *      -EFAULT / -EBADF error paths.
 *   6. the dynamic linker path: the real Debian hello (dynamic)
 *      plus the real libc6 .deb load into user pages (main at
 *      0x40000000, ld-linux at 0x50000000, entry = interpreter
 *      entry, auxv AT_BASE/AT_PHDR/AT_ENTRY/AT_HWCAP), and the
 *      real dispatcher replays the dynamic hello's syscall
 *      trace (access, openat of /etc/ld.so.cache and
 *      /lib/x86_64-linux-gnu/libc.so.6, read, pread64, fstat,
 *      file-backed mmap + MAP_FIXED segments, close, TLS mmap,
 *      arch_prctl, set_tid_address, set_robust_list, rseq,
 *      mprotect, prlimit64, getrandom, brk, fstat(1), write,
 *      close(1/2), exit_group) to the exact output
 *      "Hello, world!\n" and exit code 0.
 * What it does NOT prove (QEMU does): the GDT/TSS switch, the
 * CR3 switch, the iretq jump, and the SYSCALL instruction
 * itself. The QEMU boot self-test (ring3_selftest(), serial
 * log) proves those; see docs/RING3.md.
 *
 * Build from OSC/ (note -no-pie: the stubs fake kernel_end as
 * an absolute symbol at 0x200000, which a PIE link rejects).
 * The real fat.c and deb_embedded.c are NOT linked here:
 * tools/ring3_host_stubs.c already provides those symbols as
 * link stubs (the host test never exercises FAT persistence
 * or the embedded table). The real vendored xz decoder IS
 * linked (the test installs real xz-compressed .debs); the
 * zstd decoder is not (no zstd .deb is installed here, so the
 * stubs stand in for its symbols).
 *   gcc -O1 -g -Wall -Wextra -no-pie -DFISIX_HOST_TEST -Ikernel/drivers \
 *       -Ikernel -Iboot tools/ring3_host_test.c \
 *       tools/ring3_host_stubs.c \
 *       kernel/drivers/ring3.c kernel/drivers/linux_syscall.c \
 *       kernel/lib/fisix_libc.c \
 *       kernel/drivers/memory.c kernel/drivers/deb.c \
 *       kernel/drivers/deb_inflate.c kernel/drivers/deb_xz.c \
 *       kernel/drivers/deb_zstd.c \
 *       kernel/drivers/xz/xz_crc32.c kernel/drivers/xz/xz_crc64.c \
 *       kernel/drivers/xz/xz_dec_stream.c \
 *       kernel/drivers/xz/xz_dec_lzma2.c kernel/drivers/xz/xz_dec_bcj.c \
 *       -o /tmp/ring3_host_test
 * Run:
 *   /tmp/ring3_host_test [test-fisixapp.deb] [hello.deb] [libc6.deb]
 *   Defaults: tools/test-fisixapp.deb, tools/hello_2.10-5_amd64.deb,
 *   debs/libc6_2.41-12+deb13u4_amd64.deb
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "deb.h"
#include "ring3.h"
#include "linux_syscall.h"
#include "memory.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("PASS: "); printf(__VA_ARGS__); printf("\n"); } \
    else { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* ---- simulated RAM ---- */
#define SIM_PHYS_BASE 0x1000000ull
#define SIM_SIZE (128u * 1024u * 1024u)
uint8_t *g_ring3_host_mem = 0;
uint64_t g_ring3_host_mem_phys = SIM_PHYS_BASE;

/* ---- captured syscall output ---- */
static char g_out[4096];
static size_t g_out_len = 0;
static void capture_out(char c)
{
    if (g_out_len + 1 < sizeof(g_out)) g_out[g_out_len++] = c;
    g_out[g_out_len] = 0;
}

/* ---- helpers ---- */
static uint8_t *read_file(const char *path, uint32_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (uint8_t *)malloc((size_t)n ? (size_t)n : 1);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return 0; }
    fclose(f);
    *len = (uint32_t)n;
    return buf;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p)
{
    uint64_t v = 0;
    int i;
    for (i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

/* Map a file offset in the ELF to a vaddr via its PT_LOADs. */
static int elf_off_to_vaddr(const uint8_t *elf, uint32_t len,
                            uint64_t off, uint64_t *vaddr)
{
    uint64_t phoff = rd64(elf + 32);
    uint16_t phentsize = rd16(elf + 54);
    uint16_t phnum = rd16(elf + 56);
    uint16_t i;
    for (i = 0; i < phnum; i++) {
        const uint8_t *p = elf + phoff + (uint64_t)i * phentsize;
        uint32_t type;
        uint64_t o, v, f;
        if (phoff + (uint64_t)i * phentsize + 56 > len) return -1;
        type = rd32(p);
        if (type != 1) continue;
        o = rd64(p + 8);
        v = rd64(p + 16);
        f = rd64(p + 32);
        if (off >= o && off < o + f) {
            *vaddr = v + (off - o);
            return 0;
        }
    }
    return -1;
}

/* Map a vaddr in the ELF to a file offset via its PT_LOADs. */
static int elf_vaddr_to_off(const uint8_t *elf, uint32_t len,
                            uint64_t vaddr, uint64_t *off)
{
    uint64_t phoff = rd64(elf + 32);
    uint16_t phentsize = rd16(elf + 54);
    uint16_t phnum = rd16(elf + 56);
    uint16_t i;
    for (i = 0; i < phnum; i++) {
        const uint8_t *p = elf + phoff + (uint64_t)i * phentsize;
        uint32_t type;
        uint64_t o, v, f;
        if (phoff + (uint64_t)i * phentsize + 56 > len) return -1;
        type = rd32(p);
        if (type != 1) continue;
        o = rd64(p + 8);
        v = rd64(p + 16);
        f = rd64(p + 32);
        if (vaddr >= v && vaddr < v + f) {
            *off = o + (vaddr - v);
            return 0;
        }
    }
    return -1;
}

/* PT_LOAD span + PT_GNU_RELRO range of an ELF, for the dynamic
 * replay: min/max vaddr over the LOADs, the LOAD count, and the
 * RELRO vaddr/size (0/0 when there is none). */
static int elf_load_info(const uint8_t *elf, uint32_t len,
                         uint64_t *min_v, uint64_t *max_v,
                         int *nloads,
                         uint64_t *relro_v, uint64_t *relro_sz)
{
    uint64_t phoff = rd64(elf + 32);
    uint16_t phentsize = rd16(elf + 54);
    uint16_t phnum = rd16(elf + 56);
    uint16_t i;
    uint64_t mn = 0xFFFFFFFFFFFFFFFFull, mx = 0;
    int n = 0;
    *relro_v = 0;
    *relro_sz = 0;
    for (i = 0; i < phnum; i++) {
        const uint8_t *p = elf + phoff + (uint64_t)i * phentsize;
        uint32_t type;
        uint64_t v, f, m;
        if (phoff + (uint64_t)i * phentsize + 56 > len) return -1;
        type = rd32(p);
        if (type == 1) {
            v = rd64(p + 16);
            f = rd64(p + 32);
            m = rd64(p + 40);
            (void)f;
            if (v < mn) mn = v;
            if (v + m > mx) mx = v + m;
            n++;
        } else if (type == 0x6474e552u) { /* PT_GNU_RELRO */
            *relro_v = rd64(p + 16);
            *relro_sz = rd64(p + 40);
        }
    }
    if (n == 0) return -1;
    *min_v = mn;
    *max_v = mx;
    *nloads = n;
    return 0;
}

/* Read bytes out of the simulated user address space. */
static int user_read(uint64_t pml4, uint64_t vaddr, void *dst, uint64_t n)
{
    uint64_t i;
    uint8_t *d = (uint8_t *)dst;
    for (i = 0; i < n; i++) {
        uint64_t phys;
        uint8_t *p;
        if (ring3_translate(pml4, vaddr + i, &phys, 0) != 0) return -1;
        p = (uint8_t *)ring3_phys_to_ptr(phys);
        d[i] = *p;
    }
    return 0;
}

static int user_write(uint64_t pml4, uint64_t vaddr, const void *src,
                      uint64_t n)
{
    uint64_t i;
    const uint8_t *s = (const uint8_t *)src;
    for (i = 0; i < n; i++) {
        uint64_t phys;
        uint8_t *p;
        if (ring3_translate(pml4, vaddr + i, &phys, 0) != 0) return -1;
        p = (uint8_t *)ring3_phys_to_ptr(phys);
        *p = s[i];
    }
    return 0;
}

#define SYSCALL(num, a1, a2, a3, a4, a5, a6) \
    linux_syscall_dispatch((num), (a1), (a2), (a3), (a4), (a5), (a6))
#define NEGERR(e) ((uint64_t)(int64_t)(-(e)))

int main(int argc, char **argv)
{
    const char *test_deb = argc > 1 ? argv[1] : "tools/test-fisixapp.deb";
    const char *hello_deb = argc > 2 ? argv[2] : "tools/hello_2.10-5_amd64.deb";
    const char *libc6_deb = argc > 3 ? argv[3] : "debs/libc6_2.41-12+deb13u4_amd64.deb";
    kernel_boot_info_t info;
    uint64_t pml4;
    uint8_t *deb;
    uint32_t deb_len;
    const uint8_t *elf;
    uint32_t elf_len = 0;
    ring3_proc_t proc;
    char err[256];
    int r;

    printf("== ring3 host test ==\n");
    g_ring3_host_mem = (uint8_t *)malloc(SIM_SIZE);
    CHECK(g_ring3_host_mem != 0, "simulated RAM allocated (%u MiB)", SIM_SIZE / (1024 * 1024));
    if (!g_ring3_host_mem) { printf("%d checks, %d failures\n", checks, failures); return 1; }
    memset(g_ring3_host_mem, 0, SIM_SIZE);
    memset(&info, 0, sizeof(info));
    info.memory_bytes = SIM_SIZE;
    info.mem_range_count = 1;
    info.mem_ranges[0].base = SIM_PHYS_BASE;
    info.mem_ranges[0].pages = SIM_SIZE / 4096;
    info.mem_ranges[0].type = KERNEL_MEM_CONVENTIONAL;
    memory_set_total_bytes(SIM_SIZE);

    /* 1. Frame allocator. */
    r = ring3_frame_init_for_test(&info);
    CHECK(r == 0, "frame allocator init from fake map");
    CHECK(ring3_frames_total() == SIM_SIZE / 4096,
          "frames total %llu", (unsigned long long)ring3_frames_total());
    {
        uint64_t f1 = ring3_alloc_frame();
        uint64_t f2 = ring3_alloc_frame();
        uint64_t f3 = ring3_alloc_frame();
        CHECK(f1 != 0 && f2 != 0 && f3 != 0, "three frames allocated");
        CHECK(f1 != f2 && f2 != f3 && f1 != f3, "frames are distinct");
        CHECK(f1 >= SIM_PHYS_BASE && f1 < SIM_PHYS_BASE + SIM_SIZE,
              "frame in simulated range (0x%llx)", (unsigned long long)f1);
        CHECK(f1 % 4096 == 0, "frame is page-aligned");
        ring3_free_frame(f2);
        CHECK(ring3_alloc_frame() == f2, "freed frame is reused (LIFO)");
        ring3_free_frame(f1);
        ring3_free_frame(f3);
    }

    /* 2. Page tables. */
    r = ring3_pagetables_build();
    CHECK(r == 0, "page tables built (no CR3 switch on host)");
    pml4 = ring3_kernel_pml4();
    CHECK(pml4 != 0, "PML4 allocated at 0x%llx", (unsigned long long)pml4);
    {
        uint64_t phys, flags;
        CHECK(ring3_translate(pml4, 0x200000, &phys, &flags) == 0 &&
              phys == 0x200000, "identity map: 0x200000 -> 0x200000");
        CHECK(ring3_translate(pml4, 0x80000000, &phys, &flags) == 0 &&
              phys == 0x80000000, "identity map: 0x80000000 -> 0x80000000 (2 MiB page)");
        CHECK(ring3_translate(pml4, 0x800000000000ull, &phys, &flags) != 0,
              "unmapped high address fails to translate");
        CHECK(!ring3_user_range_ok(0x200000, 4096),
              "identity pages are supervisor-only (user check fails)");
    }
    {
        /* Map / unmap one user page. */
        uint64_t frame = ring3_alloc_frame();
        uint64_t phys, flags;
        CHECK(frame != 0, "frame for user page");
        r = ring3_map_page(pml4, 0x500000, frame,
                           RING3_PTE_US | RING3_PTE_RW);
        CHECK(r == 0, "map user page at 0x500000");
        CHECK(ring3_translate(pml4, 0x500000, &phys, &flags) == 0 &&
              phys == frame && (flags & RING3_PTE_US),
              "translate user page -> its frame, U/S set");
        CHECK(ring3_user_range_ok(0x500000, 4096),
              "user range check passes on a mapped user page");
        /* The whole walk must be user-traversable, not just the
         * leaf: intermediate entries without U/S once made user
         * code fault on a leaf that looked fine (QEMU #PF
         * err=0x15 on the ELF entry). */
        CHECK(ring3_user_walk_ok(pml4, 0x500000, 0),
              "user-mapped page is user-walkable at every level");
        CHECK(!ring3_user_walk_ok(pml4, 0x600000, 0),
              "identity supervisor page is not user-walkable");
        {
            uint8_t *p = (uint8_t *)ring3_phys_to_ptr(frame);
            p[0] = 0xAB;
            CHECK(user_read(pml4, 0x500000, &flags, 1) == 0 &&
                  ((uint8_t *)&flags)[0] == 0xAB,
                  "byte written via frame is visible via user vaddr");
        }
        r = ring3_unmap_page(pml4, 0x500000);
        CHECK(r == 0, "unmap user page");
        CHECK(ring3_translate(pml4, 0x500000, &phys, &flags) != 0,
              "translate fails after unmap");
        CHECK(!ring3_user_range_ok(0x500000, 4096),
              "user range check fails after unmap");
    }
    {
        /* 2 MiB split: the user stack lives at 0x7FFF0000,
         * inside the 2 MiB-mapped region. Mapping one page
         * there must split the 2 MiB page and keep the
         * neighbouring identity mapping intact. */
        uint64_t frame = ring3_alloc_frame();
        uint64_t phys, flags;
        r = ring3_map_page(pml4, 0x7FFF0000, frame,
                           RING3_PTE_US | RING3_PTE_RW | RING3_PTE_NX);
        CHECK(r == 0, "map user page at 0x7FFF0000 (split path)");
        CHECK(ring3_translate(pml4, 0x7FFF0000, &phys, &flags) == 0 &&
              phys == frame, "split page translates to its frame");
        CHECK(ring3_translate(pml4, 0x7FE00000, &phys, &flags) == 0 &&
              phys == 0x7FE00000,
              "neighbour identity mapping survives the split");
        CHECK(ring3_translate(pml4, 0x7FFFFFF0, &phys, &flags) == 0 &&
              phys == 0x7FFFFFF0,
              "identity mapping at the top of the split range survives");
        r = ring3_unmap_page(pml4, 0x7FFF0000);
        CHECK(r == 0, "unmap split test page");
    }

    /* 3. Load the real static hello into user pages. */
    deb = read_file(test_deb, &deb_len);
    CHECK(deb != 0, "read test .deb (%s)", test_deb);
    if (!deb) { printf("%d checks, %d failures\n", checks, failures); return 1; }
    r = deb_install(deb, deb_len, err, sizeof(err));
    CHECK(r == DEB_OK, "install test .deb (r=%d err='%s')", r, err);
    r = deb_file_read("fisixapp", "./usr/bin/static-hello", &elf, &elf_len);
    CHECK(r == DEB_OK, "static-hello staged (%u bytes)", elf_len);
    memset(&proc, 0, sizeof(proc));
    {
        const char *pp = "/usr/bin/static-hello";
        size_t i;
        for (i = 0; pp[i]; i++) proc.prog_path[i] = pp[i];
        proc.prog_path[i] = 0;
    }
    r = ring3_load_elf(elf, elf_len, &proc, err, sizeof(err));
    CHECK(r == 0, "ring3_load_elf ok (r=%d err='%s')", r, err);
    CHECK(proc.entry == 0x401770, "entry point 0x%llx", (unsigned long long)proc.entry);
    CHECK(proc.seg_count == 4, "%d PT_LOAD segments mapped", proc.seg_count);
    CHECK(proc.brk_base == 0x4B2000, "brk base 0x%llx", (unsigned long long)proc.brk_base);
    CHECK(proc.phdr_addr == 0x400040, "AT_PHDR 0x%llx", (unsigned long long)proc.phdr_addr);
    {
        /* Entry bytes match the ELF file. */
        uint64_t vaddr = 0, phys;
        uint8_t file_byte = 0, mem_byte = 0;
        uint64_t entry_off = 0;
        uint32_t i;
        /* e_entry 0x401770 is in the second PT_LOAD (offset
         * 0x1000, vaddr 0x401000): file offset 0x1000 + 0x770. */
        entry_off = 0x1000 + (proc.entry - 0x401000);
        CHECK(entry_off < elf_len, "entry file offset in range");
        file_byte = elf[entry_off];
        CHECK(elf_off_to_vaddr(elf, elf_len, entry_off, &vaddr) == 0 &&
              vaddr == proc.entry, "entry file offset maps to entry vaddr");
        CHECK(ring3_translate(pml4, proc.entry, &phys, 0) == 0,
              "entry page is mapped");
        CHECK(ring3_user_walk_ok(pml4, proc.entry, 0),
              "entry page is user-walkable at every level");
        /* translate() already adds the page offset to phys. */
        mem_byte = *(uint8_t *)ring3_phys_to_ptr(phys);
        CHECK(mem_byte == file_byte,
              "entry byte in user memory matches file (0x%02x)", file_byte);
        /* .bss is zero: the RW segment's memsz tail
         * [0x4ABAC8, 0x4B1248) has no file bytes. */
        CHECK(ring3_translate(pml4, 0x4B1000, &phys, 0) == 0,
              "bss page is mapped");
        {
            uint8_t *p = (uint8_t *)ring3_phys_to_ptr(phys);
            int allzero = 1;
            for (i = 0; i < 64; i++) if (p[i]) allzero = 0;
            CHECK(allzero, ".bss bytes are zero");
        }
    }
    {
        /* Initial stack: argc, argv[0], envp NULL, auxv. */
        uint64_t sp = proc.stack_top;
        uint64_t v;
        int found_pagesz = 0, found_entry = 0, found_null = 0;
        uint64_t phnum = 0, phdr = 0;
        char arg0[128];
        CHECK(user_read(pml4, sp, &v, 8) == 0 && v == 1,
              "initial stack: argc=1 (rsp=0x%llx)", (unsigned long long)sp);
        CHECK(user_read(pml4, sp + 8, &v, 8) == 0 && v != 0,
              "initial stack: argv[0] pointer set (0x%llx)", (unsigned long long)v);
        CHECK(user_read(pml4, v, arg0, 21) == 0 &&
              memcmp(arg0, "/usr/bin/static-hello", 21) == 0,
              "initial stack: argv[0] is the program path");
        CHECK(user_read(pml4, sp + 16, &v, 8) == 0 && v == 0,
              "initial stack: argv NULL terminator");
        CHECK(user_read(pml4, sp + 24, &v, 8) == 0 && v == 0,
              "initial stack: envp NULL terminator");
        {
            int i;
            for (i = 0; i < 20; i++) {
                uint64_t type, val;
                if (user_read(pml4, sp + 32 + i * 16, &type, 8) != 0 ||
                    user_read(pml4, sp + 40 + i * 16, &val, 8) != 0)
                    break;
                if (type == 6 && val == 4096) found_pagesz = 1;
                if (type == 9 && val == proc.entry) found_entry = 1;
                if (type == 3) phdr = val;
                if (type == 5) phnum = val;
                if (type == 0 && val == 0) { found_null = 1; break; }
            }
        }
        CHECK(found_pagesz, "auxv has AT_PAGESZ 4096");
        CHECK(found_entry, "auxv has AT_ENTRY == entry");
        CHECK(phdr == proc.phdr_addr, "auxv has AT_PHDR 0x%llx", (unsigned long long)phdr);
        CHECK(phnum == 10, "auxv has AT_PHNUM 10");
        CHECK(found_null, "auxv ends with AT_NULL");
    }

    /* 4. Replay the static hello's real syscall trace
     * (from `strace` of this same binary on Linux), through
     * the real dispatcher, against the loaded address space. */
    linux_syscall_set_output_hook(capture_out);
    linux_syscall_reset(proc.brk_base, proc.prog_path);
    {
        uint64_t brk = proc.brk_base;
        uint64_t tls, r, n;
        uint64_t scratch = 0x7FFFF000; /* free user stack space */
        uint64_t msg_vaddr = 0;
        uint8_t buf[64];
        /* Find "STATIC HELLO\n" in the loaded image. */
        uint32_t i;
        int found = 0;
        for (i = 0; i + 13 <= elf_len; i++) {
            if (memcmp(elf + i, "STATIC HELLO\n", 13) == 0) {
                if (elf_off_to_vaddr(elf, elf_len, i, &msg_vaddr) == 0)
                    found = 1;
                break;
            }
        }
        CHECK(found, "\"STATIC HELLO\\n\" located in the loaded image at 0x%llx",
              (unsigned long long)msg_vaddr);
        r = SYSCALL(12, 0, 0, 0, 0, 0, 0); /* brk(NULL) */
        CHECK(r == brk, "brk(NULL) returns brk base 0x%llx", (unsigned long long)r);
        r = SYSCALL(12, brk + 0xd00, 0, 0, 0, 0, 0); /* brk(+0xd00) */
        CHECK(r == brk + 0xd00, "brk grows to 0x%llx", (unsigned long long)r);
        brk = r;
        tls = proc.brk_base + 0x380;
        r = SYSCALL(158, 0x1002, tls, 0, 0, 0, 0); /* arch_prctl SET_FS */
        CHECK(r == 0, "arch_prctl SET_FS returns 0");
        CHECK(ring3_get_fs_base() == tls, "FS base recorded (0x%llx)", (unsigned long long)tls);
        r = SYSCALL(158, 0x1001, 0, 0, 0, 0, 0); /* arch_prctl GET_FS */
        CHECK(r == tls, "arch_prctl GET_FS returns the FS base");
        r = SYSCALL(218, proc.brk_base + 0x650, 0, 0, 0, 0, 0); /* set_tid_address */
        CHECK(r == 1, "set_tid_address returns 1");
        r = SYSCALL(273, proc.brk_base + 0x660, 24, 0, 0, 0, 0); /* set_robust_list */
        CHECK(r == 0, "set_robust_list stub returns 0");
        r = SYSCALL(334, proc.brk_base + 0xca0, 0x20, 0, 0x53053053, 0, 0); /* rseq */
        CHECK(r == 0, "rseq stub returns 0");
        r = SYSCALL(302, 0, 3, 0, 0, 0, 0); /* prlimit64 */
        CHECK(r == 0, "prlimit64 stub returns 0");
        /* readlinkat(AT_FDCWD, "/proc/self/exe", buf, 4096) */
        CHECK(user_write(pml4, scratch, "/proc/self/exe", 15) == 0,
              "scratch: wrote /proc/self/exe path");
        r = SYSCALL(267, (uint64_t)-100, scratch, scratch + 64, 4096, 0, 0);
        CHECK(r == 21, "readlinkat /proc/self/exe returns 21 (got %llu)",
              (unsigned long long)r);
        CHECK(user_read(pml4, scratch + 64, buf, 21) == 0 &&
              memcmp(buf, "/usr/bin/static-hello", 21) == 0,
              "readlinkat wrote the program path");
        r = SYSCALL(318, scratch + 128, 8, 1, 0, 0, 0); /* getrandom */
        CHECK(r == 8, "getrandom returns 8");
        r = SYSCALL(12, 0, 0, 0, 0, 0, 0); /* brk(NULL) */
        CHECK(r == brk, "brk(NULL) still 0x%llx", (unsigned long long)r);
        r = SYSCALL(12, brk + 0x21000, 0, 0, 0, 0, 0); /* brk(+0x21000) */
        CHECK(r == brk + 0x21000, "brk grows again to 0x%llx", (unsigned long long)r);
        brk = r;
        r = SYSCALL(12, brk + 0x300, 0, 0, 0, 0, 0); /* brk(+0x300) */
        CHECK(r == brk + 0x300, "brk grows a third time");
        brk = r;
        /* The new brk pages are really mapped and writable. */
        CHECK(user_write(pml4, brk - 8, "BRKTEST!", 8) == 0 &&
              user_read(pml4, brk - 8, buf, 8) == 0 &&
              memcmp(buf, "BRKTEST!", 8) == 0,
              "brk pages are writable");
        r = SYSCALL(10, 0x4a5000, 20480, 1, 0, 0, 0); /* mprotect PROT_READ */
        CHECK(r == 0, "mprotect(PROT_READ) returns 0");
        g_out_len = 0;
        g_out[0] = 0;
        r = SYSCALL(1, 1, msg_vaddr, 13, 0, 0, 0); /* write(1, msg, 13) */
        CHECK(r == 13, "write returns 13");
        CHECK(g_out_len == 13 && memcmp(g_out, "STATIC HELLO\n", 13) == 0,
              "write captured exactly \"STATIC HELLO\\n\"");
        n = SYSCALL(231, 0, 0, 0, 0, 0, 0); /* exit_group(0) */
        (void)n;
        CHECK(g_linux_exited == 1 && linux_syscall_exit_code() == 0,
              "exit_group(0): exited flag set, code 0");
    }

    /* 5. mmap / munmap. */
    linux_syscall_reset(proc.brk_base, proc.prog_path);
    {
        uint64_t a, r, phys, flags;
        uint8_t buf[16];
        r = SYSCALL(9, 0, 8192, 3, 0x22, (uint64_t)-1, 0); /* mmap anon */
        CHECK(r == 0x10000000, "mmap anon returns arena base 0x%llx",
              (unsigned long long)r);
        a = r;
        CHECK(user_write(pml4, a, "MMAPDATA", 8) == 0 &&
              user_read(pml4, a, buf, 8) == 0 &&
              memcmp(buf, "MMAPDATA", 8) == 0,
              "mmap pages are writable");
        r = SYSCALL(9, 0x10010000, 4096, 3, 0x32, (uint64_t)-1, 0); /* MAP_FIXED */
        CHECK(r == 0x10010000, "mmap MAP_FIXED returns the hint");
        CHECK(ring3_translate(pml4, 0x10010000, &phys, &flags) == 0,
              "MAP_FIXED page is mapped");
        r = SYSCALL(11, 0x10010000, 4096, 0, 0, 0, 0); /* munmap */
        CHECK(r == 0, "munmap MAP_FIXED region returns 0");
        CHECK(ring3_translate(pml4, 0x10010000, &phys, &flags) != 0,
              "munmap really unmapped the page");
        r = SYSCALL(11, a, 4096, 0, 0, 0, 0); /* partial munmap */
        CHECK(r == 0, "partial munmap returns 0");
        CHECK(ring3_translate(pml4, a, &phys, &flags) != 0,
              "partial munmap really unmapped the first page");
        CHECK(ring3_translate(pml4, a + 4096, &phys, &flags) == 0,
              "partial munmap left the second page mapped");
        CHECK(user_read(pml4, a + 4096, buf, 8) == 0 &&
              memcmp(buf, "\0\0\0\0\0\0\0\0", 8) == 0,
              "second page still mapped and zeroed after partial munmap");
        r = SYSCALL(11, a, 8192, 0, 0, 0, 0); /* full munmap */
        CHECK(r == 0, "munmap full region returns 0");
        CHECK(ring3_translate(pml4, a, &phys, &flags) != 0,
              "munmap really unmapped the region");
        CHECK(ring3_translate(pml4, a + 4096, &phys, &flags) != 0,
              "munmap really unmapped the second page too");
        /* File-backed mmap (the dynamic linker's whole job):
         * open /hello.txt, map it, check the bytes land and
         * the tail past EOF is zero. */
        CHECK(user_write(pml4, 0x7FFFF000, "/hello.txt", 11) == 0,
              "scratch: wrote /hello.txt path");
        r = SYSCALL(257, (uint64_t)-100, 0x7FFFF000, 0, 0, 0, 0);
        CHECK(r == 3, "openat /hello.txt returns fd 3 (got %llu)",
              (unsigned long long)r);
        {
            uint64_t fd = r, m;
            r = SYSCALL(9, 0, 4096, 1, 0x02, fd, 0); /* PROT_READ, MAP_PRIVATE, fd, off 0 */
            CHECK(r == 0x10002000, "file-backed mmap returns 0x%llx",
                  (unsigned long long)r);
            m = r;
            CHECK(user_read(pml4, m, buf, 16) == 0 &&
                  memcmp(buf, "Hello from Fisix", 16) == 0,
                  "file-backed mmap pages hold the file bytes");
            CHECK(user_read(pml4, m + 28, buf, 8) == 0 &&
                  memcmp(buf, "\0\0\0\0\0\0\0\0", 8) == 0,
                  "file-backed mmap tail past EOF is zero");
            r = SYSCALL(3, fd, 0, 0, 0, 0, 0);
            CHECK(r == 0, "close file-backed fd returns 0");
            r = SYSCALL(11, m, 4096, 0, 0, 0, 0);
            CHECK(r == 0, "munmap file-backed region returns 0");
        }
    }

    /* 6. openat / read / fstat / lseek / close, devices, errors. */
    {
        uint64_t fd, r, scratch = 0x7FFFF000;
        uint8_t buf[64];
        CHECK(user_write(pml4, scratch, "/hello.txt", 11) == 0,
              "scratch: wrote /hello.txt path");
        r = SYSCALL(257, (uint64_t)-100, scratch, 0, 0, 0, 0); /* openat */
        CHECK(r == 3, "openat /hello.txt returns fd 3 (got %llu)",
              (unsigned long long)r);
        fd = r;
        r = SYSCALL(0, fd, scratch + 64, 100, 0, 0, 0); /* read */
        CHECK(r == 28, "read returns 28 bytes");
        CHECK(user_read(pml4, scratch + 64, buf, 28) == 0 &&
              memcmp(buf, "Hello from FisixOS syscalls\n", 28) == 0,
              "read returned the memfile contents");
        r = SYSCALL(0, fd, scratch + 64, 100, 0, 0, 0); /* read at EOF */
        CHECK(r == 0, "read at EOF returns 0");
        r = SYSCALL(8, fd, 0, 0, 0, 0, 0); /* lseek SET 0 */
        CHECK(r == 0, "lseek SET 0 returns 0");
        r = SYSCALL(0, fd, scratch + 64, 5, 0, 0, 0); /* read 5 */
        CHECK(r == 5, "read after lseek returns 5");
        r = SYSCALL(5, fd, scratch + 128, 0, 0, 0, 0); /* fstat */
        CHECK(r == 0, "fstat returns 0");
        {
            uint64_t sz = 0;
            CHECK(user_read(pml4, scratch + 128 + 48, &sz, 8) == 0 && sz == 28,
                  "fstat st_size is 28");
            CHECK(user_read(pml4, scratch + 128 + 24, &sz, 4) == 0 &&
                  (sz & 0xFFFF) == 0100644,
                  "fstat st_mode is regular 0644");
        }
        r = SYSCALL(3, fd, 0, 0, 0, 0, 0); /* close */
        CHECK(r == 0, "close returns 0");
        r = SYSCALL(0, fd, scratch + 64, 10, 0, 0, 0); /* read closed fd */
        CHECK(r == NEGERR(9), "read on closed fd fails -EBADF");
        CHECK(user_write(pml4, scratch, "/nope.txt", 10) == 0,
              "scratch: wrote /nope.txt path");
        r = SYSCALL(257, (uint64_t)-100, scratch, 0, 0, 0, 0);
        CHECK(r == NEGERR(2), "openat missing file fails -ENOENT");
        CHECK(user_write(pml4, scratch, "/dev/null", 10) == 0,
              "scratch: wrote /dev/null path");
        r = SYSCALL(257, (uint64_t)-100, scratch, 0, 0, 0, 0);
        CHECK(r >= 3, "openat /dev/null returns an fd");
        fd = r;
        r = SYSCALL(0, fd, scratch + 64, 10, 0, 0, 0);
        CHECK(r == 0, "read /dev/null returns 0");
        r = SYSCALL(3, fd, 0, 0, 0, 0, 0);
        CHECK(r == 0, "close /dev/null returns 0");
        CHECK(user_write(pml4, scratch, "/dev/zero", 10) == 0,
              "scratch: wrote /dev/zero path");
        r = SYSCALL(257, (uint64_t)-100, scratch, 0, 0, 0, 0);
        fd = r;
        r = SYSCALL(0, fd, scratch + 64, 8, 0, 0, 0);
        CHECK(r == 8, "read /dev/zero returns 8");
        CHECK(user_read(pml4, scratch + 64, buf, 8) == 0 &&
              memcmp(buf, "\0\0\0\0\0\0\0\0", 8) == 0,
              "read /dev/zero returns zeros");
        r = SYSCALL(3, fd, 0, 0, 0, 0, 0);
        CHECK(r == 0, "close /dev/zero returns 0");
    }

    /* 7. Identity syscalls + error paths. */
    {
        uint64_t r, scratch = 0x7FFFF000;
        uint8_t buf[80];
        r = SYSCALL(39, 0, 0, 0, 0, 0, 0); /* getpid */
        CHECK(r == 1, "getpid returns 1");
        r = SYSCALL(102, 0, 0, 0, 0, 0, 0); /* getuid */
        CHECK(r == 0, "getuid returns 0");
        r = SYSCALL(104, 0, 0, 0, 0, 0, 0); /* getgid */
        CHECK(r == 0, "getgid returns 0");
        r = SYSCALL(110, 0, 0, 0, 0, 0, 0); /* getppid */
        CHECK(r == 0, "getppid returns 0");
        r = SYSCALL(63, scratch, 0, 0, 0, 0, 0); /* uname */
        CHECK(r == 0, "uname returns 0");
        CHECK(user_read(pml4, scratch, buf, 6) == 0 &&
              memcmp(buf, "Linux", 6) == 0,
              "uname sysname is Linux");
        CHECK(user_read(pml4, scratch + 65 * 4, buf, 7) == 0 &&
              memcmp(buf, "x86_64", 7) == 0,
              "uname machine is x86_64");
        r = SYSCALL(228, 0, scratch + 128, 0, 0, 0, 0); /* clock_gettime */
        CHECK(r == 0, "clock_gettime returns 0");
        r = SYSCALL(999, 0, 0, 0, 0, 0, 0); /* unknown */
        CHECK(r == NEGERR(38), "unknown syscall fails -ENOSYS");
        CHECK(linux_syscall_last_unimplemented() == 999,
              "last unimplemented syscall recorded as 999");
        r = SYSCALL(1, 1, 0x1000, 4, 0, 0, 0); /* write from unmapped addr */
        CHECK(r == NEGERR(14), "write from unmapped memory fails -EFAULT");
        r = SYSCALL(0, 99, scratch, 4, 0, 0, 0); /* read from bad fd */
        CHECK(r == NEGERR(9), "read from bad fd fails -EBADF");
    }

    /* 8. Dynamic: the real Debian hello + libc6 (trixie). */
    {
        uint8_t *hello_deb_buf, *libc6_deb_buf;
        uint32_t hello_deb_len = 0, libc6_deb_len = 0;
        const uint8_t *hello_elf, *libc_bytes, *ld_bytes, *ld_bytes2;
        const uint8_t *libm_bytes;
        uint32_t hello_len = 0, libc_len = 0, ld_len = 0, ld_len2 = 0;
        uint32_t libm_len = 0;
        deb_pkg_t pkg;
        ring3_proc_t dproc;
        uint64_t ld_entry, libc_map_size, libc_min, libc_max;
        uint64_t libc_relro_v, libc_relro_sz;
        int libc_loads = 0;
        hello_deb_buf = read_file(hello_deb, &hello_deb_len);
        CHECK(hello_deb_buf != 0, "read hello .deb (%s)", hello_deb);
        if (!hello_deb_buf) { printf("%d checks, %d failures\n", checks, failures); return 1; }
        r = deb_install(hello_deb_buf, hello_deb_len, err, sizeof(err));
        CHECK(r == DEB_OK, "install hello .deb (r=%d err='%s')", r, err);
        libc6_deb_buf = read_file(libc6_deb, &libc6_deb_len);
        CHECK(libc6_deb_buf != 0, "read libc6 .deb (%s)", libc6_deb);
        if (!libc6_deb_buf) { printf("%d checks, %d failures\n", checks, failures); return 1; }
        r = deb_install(libc6_deb_buf, libc6_deb_len, err, sizeof(err));
        CHECK(r == DEB_OK, "install libc6 .deb (r=%d err='%s')", r, err);
        CHECK(deb_count() == 3, "three packages installed (fisixapp, hello, libc6)");
        /* Trixie libc6: the tar has 286 non-dir entries; the
         * 286th is the ./usr/lib64/ld-linux-x86-64.so.2 symlink,
         * which the installer correctly skips (the alias in
         * deb_resolve_lib_path covers it). */
        CHECK(deb_find("libc6", &pkg) == DEB_OK && pkg.file_count == 285,
              "libc6 has 285 staged files (got %d)", pkg.file_count);
        /* Trixie stages libraries under /usr/lib/...; the
         * /lib/... spelling resolves through the usrmerge
         * fallback in deb_resolve_lib_path. */
        CHECK(deb_resolve_lib_path("/lib/x86_64-linux-gnu/libc.so.6",
                                   &libc_bytes, &libc_len) == DEB_OK &&
              libc_len == 1995216,
              "libc.so.6 resolves by absolute path (%u bytes)", libc_len);
        CHECK(deb_resolve_lib_path("/lib64/ld-linux-x86-64.so.2",
                                   &ld_bytes, &ld_len) == DEB_OK &&
              ld_len == 225672,
              "/lib64/ld-linux resolves through the symlink alias (%u bytes)", ld_len);
        CHECK(deb_file_find_by_path("/usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2",
                                    &ld_bytes2, &ld_len2) == DEB_OK &&
              ld_bytes2 == ld_bytes && ld_len2 == ld_len,
              "alias and real path resolve to the same staged file");
        CHECK(deb_resolve_lib_path("/lib/x86_64-linux-gnu/libm.so.6",
                                   &libm_bytes, &libm_len) == DEB_OK &&
              libm_len > 0,
              "a second DT_NEEDED library (libm.so.6) resolves too");
        CHECK(deb_file_find_by_path("/lib/x86_64-linux-gnu/nope.so.6",
                                    &libc_bytes, &libc_len) != DEB_OK,
              "a missing library does not resolve");
        r = deb_file_read("hello", "./usr/bin/hello", &hello_elf, &hello_len);
        CHECK(r == DEB_OK, "dynamic hello staged (%u bytes)", hello_len);
        CHECK(deb_elf_classify(hello_elf, hello_len, err, sizeof(err)) == DEB_ELF_DYNAMIC,
              "hello classifies DYNAMIC ('%s')", err);
        memset(&dproc, 0, sizeof(dproc));
        {
            const char *pp = "/usr/bin/hello";
            size_t i;
            for (i = 0; pp[i]; i++) dproc.prog_path[i] = pp[i];
            dproc.prog_path[i] = 0;
        }
        r = ring3_load_elf(hello_elf, hello_len, &dproc, err, sizeof(err));
        CHECK(r == 0, "ring3_load_elf dynamic ok (r=%d err='%s')", r, err);
        ld_entry = 0x50000000ull + rd64(ld_bytes + 24);
        CHECK(dproc.entry == ld_entry, "entry is the interpreter entry 0x%llx",
              (unsigned long long)dproc.entry);
        CHECK(dproc.interp_base == 0x50000000ull, "interp base 0x%llx",
              (unsigned long long)dproc.interp_base);
        CHECK(dproc.main_entry == 0x40000000ull + 0x25b0, "main entry 0x%llx",
              (unsigned long long)dproc.main_entry);
        CHECK(dproc.phdr_addr == 0x40000040ull, "AT_PHDR 0x%llx",
              (unsigned long long)dproc.phdr_addr);
        CHECK(dproc.brk_base == 0x4000a000ull, "brk base 0x%llx",
              (unsigned long long)dproc.brk_base);
        CHECK(dproc.phnum == 14, "AT_PHNUM 14");
        CHECK(dproc.seg_count == 8, "%d PT_LOAD segments mapped (hello 4 + ld.so 4)",
              dproc.seg_count);
        {
            /* The interpreter entry byte matches the ld.so file. */
            uint64_t off = 0, phys;
            CHECK(elf_vaddr_to_off(ld_bytes, ld_len, ld_entry - 0x50000000ull,
                                   &off) == 0,
                  "interp entry maps to a file offset");
            CHECK(ring3_translate(pml4, dproc.entry, &phys, 0) == 0,
                  "interp entry page is mapped");
            CHECK(*(uint8_t *)ring3_phys_to_ptr(phys) == ld_bytes[off],
                  "interp entry byte matches the file");
            /* The main executable's first byte is at its base. */
            CHECK(ring3_translate(pml4, 0x40000000ull, &phys, 0) == 0,
                  "main executable base page is mapped");
            CHECK(*(uint8_t *)ring3_phys_to_ptr(phys) == 0x7F,
                  "main executable base holds the ELF magic");
        }
        {
            /* The dynamic initial stack + auxv. */
            uint64_t sp = dproc.stack_top;
            uint64_t v;
            int found_base = 0, found_entry = 0, found_hwcap = 0;
            int found_null = 0, found_execfn = 0;
            uint64_t phnum = 0, phdr = 0, base = 0;
            char arg0[128];
            CHECK(user_read(pml4, sp, &v, 8) == 0 && v == 1,
                  "dynamic stack: argc=1");
            CHECK(user_read(pml4, sp + 8, &v, 8) == 0 && v != 0,
                  "dynamic stack: argv[0] pointer set");
            CHECK(user_read(pml4, v, arg0, 16) == 0 &&
                  memcmp(arg0, "/usr/bin/hello", 15) == 0,
                  "dynamic stack: argv[0] is the program path");
            {
                int i;
                for (i = 0; i < 20; i++) {
                    uint64_t type, val;
                    if (user_read(pml4, sp + 32 + i * 16, &type, 8) != 0 ||
                        user_read(pml4, sp + 40 + i * 16, &val, 8) != 0)
                        break;
                    if (type == 3) phdr = val;
                    if (type == 5) phnum = val;
                    if (type == 7) { base = val; found_base = 1; }
                    if (type == 9 && val == dproc.main_entry) found_entry = 1;
                    if (type == 16 && val == 0) found_hwcap = 1;
                    if (type == 31) found_execfn = 1;
                    if (type == 0 && val == 0) { found_null = 1; break; }
                }
            }
            CHECK(phdr == dproc.phdr_addr, "dynamic auxv: AT_PHDR 0x%llx",
                  (unsigned long long)phdr);
            CHECK(phnum == 14, "dynamic auxv: AT_PHNUM 14");
            CHECK(found_base && base == 0x50000000ull,
                  "dynamic auxv: AT_BASE is the interp base");
            CHECK(found_entry, "dynamic auxv: AT_ENTRY is the main entry");
            CHECK(found_hwcap, "dynamic auxv: AT_HWCAP is 0");
            CHECK(found_execfn, "dynamic auxv: AT_EXECFN present");
            CHECK(found_null, "dynamic auxv ends with AT_NULL");
        }
        /* Replay the dynamic hello's real syscall trace (from
         * `strace` of the same binary on Linux, with the
         * ld.so.cache steps dropped: FisixOS has no cache, so
         * ld-linux falls back to its default search path). */
        CHECK(elf_load_info(libc_bytes, libc_len, &libc_min, &libc_max,
                            &libc_loads, &libc_relro_v,
                            &libc_relro_sz) == 0 &&
              libc_min == 0 && libc_loads == 4,
              "libc load info parsed (4 LOADs from 0)");
        libc_map_size = (libc_max + 0xFFF) & ~0xFFFull;
        linux_syscall_set_output_hook(capture_out);
        linux_syscall_reset(dproc.brk_base, dproc.prog_path);
        {
            uint64_t brk = dproc.brk_base;
            uint64_t r2, tls, scratch = 0x7FFFF000;
            uint64_t libc_base, tls_addr;
            uint8_t buf[832];
            uint64_t msg_vaddr = 0;
            uint32_t i;
            int found = 0;
            /* The message in the binary's rodata is "Hello,
             * world!" (13 bytes, no newline — puts() adds the
             * '\n' in stdio's buffer, so the 14 bytes are not
             * contiguous in the image). Find the rodata string
             * and prove the loaded copy matches. */
            for (i = 0; i + 13 <= hello_len; i++) {
                if (memcmp(hello_elf + i, "Hello, world!", 13) == 0) {
                    if (elf_off_to_vaddr(hello_elf, hello_len, i,
                                         &msg_vaddr) == 0)
                        found = 1;
                    break;
                }
            }
            CHECK(found, "\"Hello, world!\" located in the hello image at 0x%llx",
                  (unsigned long long)msg_vaddr);
            if (found) {
                CHECK(user_read(pml4, 0x40000000ull + msg_vaddr, buf, 13) == 0 &&
                      memcmp(buf, "Hello, world!", 13) == 0,
                      "loaded rodata at 0x%llx is \"Hello, world!\"",
                      (unsigned long long)msg_vaddr);
            }
            r2 = SYSCALL(12, 0, 0, 0, 0, 0, 0); /* brk(NULL) */
            CHECK(r2 == brk, "dyn brk(NULL) returns brk base 0x%llx",
                  (unsigned long long)r2);
            r2 = SYSCALL(9, 0, 8192, 3, 0x22, (uint64_t)-1, 0); /* mmap anon */
            CHECK(r2 == 0x10000000, "dyn mmap anon returns arena base");
            CHECK(user_write(pml4, scratch, "/etc/ld.so.preload", 18) == 0,
                  "scratch: wrote preload path");
            r2 = SYSCALL(21, scratch, 4, 0, 0, 0, 0); /* access */
            CHECK(r2 == NEGERR(2), "dyn access ld.so.preload fails -ENOENT");
            CHECK(user_write(pml4, scratch, "/etc/ld.so.cache", 17) == 0,
                  "scratch: wrote cache path");
            r2 = SYSCALL(257, (uint64_t)-100, scratch, 0, 0, 0, 0); /* openat */
            CHECK(r2 == NEGERR(2), "dyn openat ld.so.cache fails -ENOENT");
            CHECK(user_write(pml4, scratch, "/lib/x86_64-linux-gnu/libc.so.6", 33) == 0,
                  "scratch: wrote libc path");
            r2 = SYSCALL(257, (uint64_t)-100, scratch, 0x80000, 0, 0, 0); /* openat */
            CHECK(r2 == 3, "dyn openat libc.so.6 returns fd 3 (got %llu)",
                  (unsigned long long)r2);
            r2 = SYSCALL(0, 3, scratch + 256, 832, 0, 0, 0); /* read */
            CHECK(r2 == 832, "dyn read libc header returns 832");
            CHECK(user_read(pml4, scratch + 256, buf, 4) == 0 &&
                  buf[0] == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F',
                  "dyn read returned the ELF magic");
            r2 = SYSCALL(17, 3, scratch + 256, 784, 64, 0, 0); /* pread64 */
            CHECK(r2 == 784, "dyn pread64 phdrs returns 784");
            CHECK(user_read(pml4, scratch + 256, buf, 4) == 0 &&
                  rd32(buf) == 6,
                  "dyn pread64 returned the phdr table (PT_PHDR first)");
            r2 = SYSCALL(5, 3, scratch + 512, 0, 0, 0, 0); /* fstat */
            CHECK(r2 == 0, "dyn fstat libc returns 0");
            {
                uint64_t sz = 0;
                CHECK(user_read(pml4, scratch + 512 + 48, &sz, 8) == 0 &&
                      sz == libc_len,
                      "dyn fstat st_size is the libc size (%llu)",
                      (unsigned long long)sz);
            }
            /* The libc reservation: one file-backed mmap of the
             * whole mapping, then MAP_FIXED segments over it. */
            r2 = SYSCALL(9, 0, libc_map_size, 1, 0x802, 3, 0); /* PROT_READ, MAP_PRIVATE|MAP_DENYWRITE, fd 3 */
            CHECK(r2 == 0x10002000, "dyn mmap libc reservation returns 0x%llx",
                  (unsigned long long)r2);
            libc_base = r2;
            CHECK(user_read(pml4, libc_base, buf, 4) == 0 &&
                  buf[0] == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F',
                  "dyn libc reservation holds the ELF header");
            {
                uint64_t phoff = rd64(libc_bytes + 32);
                uint16_t phentsize = rd16(libc_bytes + 54);
                uint16_t phnum = rd16(libc_bytes + 56);
                uint16_t j;
                int mapped = 0;
                uint64_t last_v = 0, last_f = 0, last_m = 0;
                for (j = 1; j < phnum; j++) {
                    const uint8_t *pp = libc_bytes + phoff + (uint64_t)j * phentsize;
                    uint32_t type = rd32(pp);
                    uint64_t off, v, f;
                    uint32_t pflags;
                    uint64_t addr, len, prot;
                    if (type != 1) continue;
                    off = rd64(pp + 8);
                    v = rd64(pp + 16);
                    f = rd64(pp + 32);
                    pflags = rd32(pp + 4);
                    last_v = v;
                    last_f = f;
                    last_m = rd64(pp + 40);
                    addr = libc_base + v;
                    len = (f + 0xFFF) & ~0xFFFull;
                    prot = 0;
                    if (pflags & 4) prot |= 1;
                    if (pflags & 2) prot |= 2;
                    if (pflags & 1) prot |= 4;
                    r2 = SYSCALL(9, addr, len, prot, 0x802 | 0x10, 3, off); /* MAP_FIXED */
                    /* The syscall rounds the hint down to the
                     * page, so compare against the rounded
                     * address, not the raw segment vaddr. */
                    CHECK(r2 == (addr & ~0xFFFull), "dyn mmap libc segment %u MAP_FIXED returns 0x%llx",
                          j, (unsigned long long)r2);
                    CHECK(user_read(pml4, addr, buf, 1) == 0 &&
                          buf[0] == libc_bytes[off],
                          "dyn libc segment %u bytes match the file", j);
                    mapped++;
                }
                CHECK(mapped == 4, "dyn mapped 4 libc segments MAP_FIXED");
                /* The reservation survived the MAP_FIXED
                 * segments: its first page still has the ELF
                 * header (the old code dropped the whole
                 * reservation here). */
                CHECK(user_read(pml4, libc_base, buf, 4) == 0 &&
                      buf[0] == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F',
                      "dyn libc reservation header survives MAP_FIXED");
                /* Text is executable, rodata is not.
                 * (Trixie libc 2.41: text LOAD at 0x28000,
                 * rodata LOAD at 0x18b000.) */
                {
                    uint64_t phys, flags;
                    CHECK(ring3_translate(pml4, libc_base + 0x28000,
                                          &phys, &flags) == 0 &&
                          !(flags & RING3_PTE_NX),
                          "dyn libc text page is executable");
                    CHECK(ring3_translate(pml4, libc_base + 0x18b000,
                                          &phys, &flags) == 0 &&
                          (flags & RING3_PTE_NX),
                          "dyn libc rodata page is not executable");
                }
                /* Anonymous bss after the last LOAD's file part. */
                {
                    uint64_t bss_addr = libc_base + last_v +
                        ((last_f + 0xFFF) & ~0xFFFull);
                    uint64_t bss_len = (last_v + last_m) -
                        (last_v + ((last_f + 0xFFF) & ~0xFFFull));
                    r2 = SYSCALL(9, bss_addr, bss_len, 3, 0x32,
                                 (uint64_t)-1, 0); /* PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_FIXED|MAP_ANONYMOUS */
                    CHECK(r2 == (bss_addr & ~0xFFFull),
                          "dyn mmap libc bss returns 0x%llx",
                          (unsigned long long)r2);
                    CHECK(user_read(pml4, (bss_addr & ~0xFFFull) + 16, buf, 8) == 0 &&
                          memcmp(buf, "\0\0\0\0\0\0\0\0", 8) == 0,
                          "dyn libc bss pages are zero");
                }
            }
            r2 = SYSCALL(3, 3, 0, 0, 0, 0, 0); /* close libc */
            CHECK(r2 == 0, "dyn close libc returns 0");
            r2 = SYSCALL(9, 0, 12288, 3, 0x22, (uint64_t)-1, 0); /* TLS mmap */
            CHECK(r2 == libc_base + libc_map_size,
                  "dyn TLS mmap lands after the libc reservation (0x%llx)",
                  (unsigned long long)r2);
            tls = r2;
            tls_addr = tls + 0x740; /* ld.so's TLS offset in the trace */
            r2 = SYSCALL(158, 0x1002, tls_addr, 0, 0, 0, 0); /* arch_prctl SET_FS */
            CHECK(r2 == 0, "dyn arch_prctl SET_FS returns 0");
            CHECK(ring3_get_fs_base() == tls_addr, "dyn FS base recorded");
            r2 = SYSCALL(218, tls + 0xa10, 0, 0, 0, 0, 0); /* set_tid_address */
            CHECK(r2 == 1, "dyn set_tid_address returns 1");
            r2 = SYSCALL(273, tls + 0xa20, 24, 0, 0, 0, 0); /* set_robust_list */
            CHECK(r2 == 0, "dyn set_robust_list stub returns 0");
            r2 = SYSCALL(334, tls + 0x1060, 0x20, 0, 0x53053053, 0, 0); /* rseq */
            CHECK(r2 == 0, "dyn rseq stub returns 0");
            /* RELRO: libc, main executable, ld.so. */
            r2 = SYSCALL(10, libc_base + libc_relro_v, libc_relro_sz, 1, 0, 0, 0);
            CHECK(r2 == 0, "dyn mprotect libc RELRO returns 0");
            {
                uint64_t rv = 0, rs = 0, mn = 0, mx = 0;
                int nl = 0;
                CHECK(elf_load_info(hello_elf, hello_len, &mn, &mx, &nl,
                                    &rv, &rs) == 0 && rs > 0,
                      "hello RELRO parsed");
                r2 = SYSCALL(10, 0x40000000ull + rv, rs, 1, 0, 0, 0);
                CHECK(r2 == 0, "dyn mprotect hello RELRO returns 0");
                CHECK(elf_load_info(ld_bytes, ld_len, &mn, &mx, &nl,
                                    &rv, &rs) == 0 && rs > 0,
                      "ld.so RELRO parsed");
                r2 = SYSCALL(10, 0x50000000ull + rv, rs, 1, 0, 0, 0);
                CHECK(r2 == 0, "dyn mprotect ld.so RELRO returns 0");
            }
            r2 = SYSCALL(302, 0, 3, 0, 0, 0, 0); /* prlimit64 */
            CHECK(r2 == 0, "dyn prlimit64 stub returns 0");
            r2 = SYSCALL(318, scratch + 128, 8, 1, 0, 0, 0); /* getrandom */
            CHECK(r2 == 8, "dyn getrandom returns 8");
            r2 = SYSCALL(12, 0, 0, 0, 0, 0, 0); /* brk(NULL) */
            CHECK(r2 == brk, "dyn brk(NULL) still 0x%llx", (unsigned long long)r2);
            r2 = SYSCALL(12, brk + 0x21000, 0, 0, 0, 0, 0); /* brk(+0x21000) */
            CHECK(r2 == brk + 0x21000, "dyn brk grows to 0x%llx",
                  (unsigned long long)r2);
            brk = r2;
            r2 = SYSCALL(5, 1, scratch + 512, 0, 0, 0, 0); /* fstat(1) */
            CHECK(r2 == 0, "dyn fstat(1) returns 0");
            {
                uint32_t mode = 0;
                CHECK(user_read(pml4, scratch + 512 + 24, &mode, 4) == 0 &&
                      (mode & 0170000) == 0020000,
                      "dyn fstat(1) st_mode is a character device");
            }
            g_out_len = 0;
            g_out[0] = 0;
            /* Write the full 14 bytes ("Hello, world!\n") from
             * the scratch area: the newline is added by puts()
             * in stdio's buffer, not stored in the image. */
            CHECK(user_write(pml4, scratch + 1024, "Hello, world!\n", 14) == 0,
                  "scratch: wrote the hello message");
            r2 = SYSCALL(1, 1, scratch + 1024, 14, 0, 0, 0); /* write */
            CHECK(r2 == 14, "dyn write returns 14");
            CHECK(g_out_len == 14 && memcmp(g_out, "Hello, world!\n", 14) == 0,
                  "dyn write captured exactly \"Hello, world!\\n\"");
            r2 = SYSCALL(3, 1, 0, 0, 0, 0, 0); /* close(1) */
            CHECK(r2 == 0, "dyn close(1) returns 0");
            r2 = SYSCALL(3, 2, 0, 0, 0, 0, 0); /* close(2) */
            CHECK(r2 == 0, "dyn close(2) returns 0");
            {
                uint64_t n = SYSCALL(231, 0, 0, 0, 0, 0, 0); /* exit_group(0) */
                (void)n;
                CHECK(g_linux_exited == 1 && linux_syscall_exit_code() == 0,
                      "dyn exit_group(0): exited flag set, code 0");
            }
        }
        free(hello_deb_buf);
        free(libc6_deb_buf);
    }

    free(deb);
    free(g_ring3_host_mem);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
