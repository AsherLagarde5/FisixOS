/* ring3_host_stubs.c - host-test stubs for ring-3 hardware.
 *
 * The host test (tools/ring3_host_test.c) links the real
 * kernel/drivers/ring3.c + linux_syscall.c, but the host has no
 * GDT, no CR3, no SYSCALL MSRs and no IDT, so the assembly entry
 * points and the IDT helpers are empty stubs here. The test never
 * calls them: it exercises the frame allocator, the page-table
 * walker, the ELF loader and the Linux syscall dispatcher against
 * a simulated RAM buffer (see ring3_host_test.c). The kernel_end
 * symbol is faked at 0x200000 (the kernel link address) so the
 * frame allocator skips the kernel image, as on hardware.
 */
#include <stdint.h>
#include <stddef.h>

__asm__(".globl kernel_end\n\t.set kernel_end, 0x200000");

/* Assembly entry points (ring3_entry.S on hardware). Never
 * called by the host test; present only so the link succeeds. */
void ring3_load_gdt(void *gdtr) { (void)gdtr; }
void ring3_enter_user(uint64_t entry, uint64_t user_rsp)
{
    (void)entry;
    (void)user_rsp;
}
void linux_syscall_entry(void) {}
void ring3_fault_pf(void) {}
void ring3_fault_gp(void) {}

/* IDT helpers (kernel/drivers/system/idt.c on hardware). The
 * host test never installs fault gates. */
uint16_t idt_current_cs(void) { return 0x08; }
void idt_set_gate(int vec, uint64_t handler, uint16_t selector,
                  uint8_t flags)
{
    (void)vec;
    (void)handler;
    (void)selector;
    (void)flags;
}

/* .fse runner (kernel/drivers/proc.c on hardware). deb.c calls
 * it for .fse files; the ring-3 test never runs one. */
int proc_run_fse(const uint8_t *file, uint32_t file_len)
{
    (void)file;
    (void)file_len;
    return 0;
}

/* GUI bridge (kernel/drivers/deb_gui.c + lvgl_port.c on
 * hardware). deb.c calls these when a .deb installs a GUI app;
 * the ring-3 test never installs one, so these are link stubs
 * only: "not bridged" and "not shown". */
int deb_gui_is_bridged(const char *pkg, const char *path)
{
    (void)pkg;
    (void)path;
    return 0;
}
int deb_gui_show(const char *pkg, const char *path)
{
    (void)pkg;
    (void)path;
    return 0;
}
void lvgl_port_resume(void) {}

/* Stubs for the concurrent "all the way" job's deb.c
 * dependencies (FAT persistence, embedded .deb lookup, zstd
 * decompression). The host test never exercises those paths
 * (it stages .deb data in memory), so these are link stubs
 * only and always report failure. Signatures are kept generic
 * on purpose: only the symbol name matters at link time, and
 * these are never called.
 *
 * There are deliberately NO xz stubs here: the real vendored
 * xz decoder (the xz sources under kernel/drivers) IS linked
 * into the host test, because the test installs real
 * xz-compressed .debs (hello, libc6). A stub xz_dec_init here
 * would conflict with the real one at link time. */
int fat_probe(const uint8_t *img, size_t len, int *is_fat32)
{
    (void)img; (void)len; (void)is_fat32;
    return -1;
}
int fat_mkdir(uint8_t *img, size_t len, const char *path)
{
    (void)img; (void)len; (void)path;
    return -1;
}
int fat_write_file(uint8_t *img, size_t len, const char *path,
                   const uint8_t *data, uint32_t data_len)
{
    (void)img; (void)len; (void)path; (void)data; (void)data_len;
    return -1;
}
int fat_read_file(const uint8_t *img, size_t len, const char *name83,
                  uint8_t *out, size_t out_cap, uint32_t *out_len)
{
    (void)img; (void)len; (void)name83; (void)out; (void)out_cap;
    (void)out_len;
    return -1;
}
int fat_exists(const uint8_t *img, size_t len, const char *path)
{
    (void)img; (void)len; (void)path;
    return 0;
}
int32_t fat_file_size(const uint8_t *img, size_t len, const char *path)
{
    (void)img; (void)len; (void)path;
    return -1;
}
int fat_format_fat32(uint8_t *img, size_t len, uint32_t spc,
                     const char *label)
{
    (void)img; (void)len; (void)spc; (void)label;
    return -1;
}
/* Simulated RAM pointer for ring3.c's host-test paths. The
 * deb host test never exercises the ring-3 page tables, so
 * this stays NULL there; ring3_host_test.c defines its own
 * strong copy, which wins over this weak one. */
__attribute__((weak)) uint8_t *g_ring3_host_mem = 0;
__attribute__((weak)) uint64_t g_ring3_host_mem_phys = 0;
int deb_embedded_find(int idx, const uint8_t **data, uint32_t *len)
{
    (void)idx; (void)data; (void)len;
    return -1;
}
void *ZSTD_createDCtx_advanced(void *a) { (void)a; return 0; }
size_t ZSTD_decompressDCtx(void *a, void *b, size_t c, const void *d,
                           size_t e)
{
    (void)a; (void)b; (void)c; (void)d; (void)e;
    return 0;
}
unsigned long long ZSTD_findDecompressedSize(const void *a, size_t b)
{
    (void)a; (void)b;
    return 0;
}
size_t ZSTD_freeDCtx(void *a) { (void)a; return 0; }
unsigned ZSTD_isError(size_t a) { (void)a; return 1; }
int ZSTD_getErrorCode(size_t a) { (void)a; return 0; }
