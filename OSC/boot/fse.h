/* .fse - FiSix Executable, v1.
 *
 * A .fse file is: a 64-byte header, then machine code+data for the
 * architecture in reserved[0] (see FSE_ARCH_* below). It is loaded
 * at FISIX_FSE_LOAD_ADDRESS by the loader terminal, and its entry
 * point is called as:
 *   int fse_main(fisix_api_t *api);
 * using the native calling convention of its architecture (first
 * arg in RDI on x86-64, X0 on AArch64, a0 on RISC-V 64), because
 * the loader itself is built that way for its internal calls. The
 * API table is the program's only way to talk to FisixOS in v1:
 * print text, print a number, and nothing else that needs a
 * syscall, because FisixOS has no userspace syscall ABI yet. A
 * .fse program must return; it must not ExitBootServices, touch
 * UEFI boot services directly, or assume any address other than
 * what it was linked at (see tools/make_fse.py).
 *
 * Header layout, little-endian, packed, 64 bytes total:
 *   u32 magic         = 'F','S','E','1' = 0x31455346
 *   u32 version       = 1
 *   u32 entry_offset  = byte offset from the start of the file
 *                       to the entry point (usually 64 + offset
 *                       of fse_main inside the linked binary)
 *   u32 code_size     = bytes after the header (code + data)
 *   u32 api_version   = 1 (v3 in practice; see below)
 *   u32 reserved[0]   = architecture (FSE_ARCH_*). 0 = x86-64,
 *                       the default: every .fse built before the
 *                       arch field existed has reserved[0] == 0
 *                       and is x86-64, so old files stay valid.
 *   u32 reserved[1..10] = 0
 *
 * Building one with GCC (cross-target, on Linux):
 *   x86_64-linux-gnu-gcc -ffreestanding -nostdlib -fno-stack-protector \
 *     -Wl,-T,tools/fse.ld -o hello.elf hello.c
 *   python3 tools/make_fse.py hello.elf hello.fse
 * then in FisixOS, after login, in the loader terminal:
 *   run hello.fse
 * or just: hello.fse
 * Other architectures use their own triple, linker script and
 * make_fse.py --arch: aarch64-linux-gnu-gcc with tools/fse-aarch64.ld
 * and --arch aarch64, riscv64-linux-gnu-gcc with tools/fse-riscv64.ld
 * and --arch riscv64. The API table layout is identical on every
 * arch; only the calling convention and the machine code differ.
 *
 * Building one with Rust (cross-target, on Linux):
 *   see tools/rust-fse/ - no_std, target x86_64-unknown-fisix,
 *   entry fse_main, same API table, same make_fse.py step.
 * Native GCC / Cargo running ON FisixOS is NOT v1: that needs a
 * FisixOS syscall ABI, a libc and a process loader in the kernel,
 * which do not exist yet. See tools/PORTING-GCC-RUST.md.
 */
#ifndef FISIX_FSE_H
#define FISIX_FSE_H

#include <stdint.h>
#include <stddef.h>

#define FISIX_FSE_MAGIC 0x31455346u
#define FISIX_FSE_VERSION 1
#define FISIX_FSE_API_VERSION 3
#define FISIX_FSE_LOAD_ADDRESS 0x300000ULL
#define FISIX_FSE_HEADER_SIZE 64
#define FISIX_FSE_MAX_CODE_SIZE (256 * 1024)

/* Architecture of the code in the file, stored in reserved[0].
 * 0 is the default for every .fse built before this field existed,
 * so all existing files are x86-64 and keep working unchanged.
 * A runner (FisixOS loader, Flame) must run the file natively on
 * its own arch and refuse (or translate, e.g. via fx86) any other
 * arch, never silently execute the wrong machine code. */
#define FSE_ARCH_X86_64  0u
#define FSE_ARCH_AARCH64 1u
#define FSE_ARCH_RISCV64 2u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t entry_offset;
    uint32_t code_size;
    uint32_t api_version;
    uint32_t reserved[11];
} __attribute__((packed)) fse_header_t;

typedef struct fisix_api {
    void (*print)(const char *ascii_text);
    void (*print_u64)(uint64_t value);
    void (*print_newline)(void);
    /* Added for editors like Nano: single-key input and file I/O.
       The first three fields never move, so v1 programs still work. */
    int (*read_key)(void);
    int (*file_read)(const char *path, char *buf, unsigned int buf_size);
    int (*file_write)(const char *path, const char *buf, unsigned int len);
    /* API v2, appended only, so v1 programs still work: the fields
       above never move. Paths use the same style as file_read /
       file_write (e.g. "SYSTEM\\APPS", "hello.txt"); an empty
       path, "\" or "/" means the volume root for dir_list.
       Return conventions: dir_list returns the entry count, and
       buf holds newline-separated names, directories suffixed
       with '/'; a name that would not fit is skipped, not cut.
       file_delete / file_rename / file_mkdir return 0 on success,
       -1 on failure (including Liveboot, where writes fail by
       design, and rename of a directory, which is not supported
       - rename is copy-then-delete for regular files).
       file_exists returns 1 if present, 0 if absent, -1 on error.
       file_size returns the file size in bytes, -1 if it cannot
       be read as a regular file. get_time fills all six fields
       from the firmware clock (0 if the clock is unavailable).
       clear_screen clears the text screen; sleep_ms stalls for
       approximately that many milliseconds (firmware Stall).
       API v3, appended only, so v1/v2 programs still work:
       poll_key returns a key code like read_key, or -1 if no
       key is waiting, without blocking. This is what makes
       real-time programs possible: the original CliPong polls
       keys every 10 ms and ticks the ball every 45 ms, which
       was impossible with blocking read_key alone. */
    int (*dir_list)(const char *path, char *buf, unsigned int buf_size);
    int (*file_delete)(const char *path);
    int (*file_rename)(const char *old_path, const char *new_path);
    int (*file_mkdir)(const char *path);
    int (*file_exists)(const char *path);
    int (*file_size)(const char *path);
    void (*get_time)(unsigned int *year, unsigned int *month, unsigned int *day,
                     unsigned int *hour, unsigned int *minute, unsigned int *second);
    void (*clear_screen)(void);
    void (*sleep_ms)(unsigned int ms);
    int (*poll_key)(void);
} fisix_api_t;

typedef int (*fse_entry_t)(fisix_api_t *api);

#endif
