# FisixOS — Ring-3 user mode + Linux syscall dispatcher

Stage 1+2 of the `.deb` / Linux ELF work (2026-11-10). A static Linux
x86-64 ELF now actually **executes in ring 3** and prints output, then
exits cleanly. Proven by the boot self-test in QEMU (OVMF) and by the
host tests below. No real-hardware boot is claimed (no `/dev/kvm` here).

## What runs

- `deb run fisixapp` (the embedded `test-fisixapp.deb`, a gcc `-static`
  hello that prints `STATIC HELLO\n`) now runs the ELF in ring 3 via
  `ring3_run_elf()` and returns its exit code. The boot self-test
  (`ring3_selftest()`) runs it at every boot and requires the exact
  output `STATIC HELLO\n` plus exit code 0; a failure is reported on
  serial and never stops the boot.
- One user process at a time. Static ELFs run, and dynamic ELFs run
  too (real ld-linux + glibc) — see `docs/DYNLINK.md`.

## Design

Files: `kernel/drivers/ring3.h`, `kernel/drivers/ring3.c`,
`kernel/drivers/ring3_entry.S`, `kernel/drivers/linux_syscall.h`,
`kernel/drivers/linux_syscall.c`.

### GDT / TSS

| Selector | Segment |
|---|---|
| `0x08` | kernel code (ring 0) |
| `0x10` | kernel data (ring 0) |
| `0x18` / SS `0x1B` | user data (ring 3) |
| `0x20` / CS `0x23` | user code (ring 3) |
| `0x28` | 64-bit TSS (16-byte descriptor) |

The TSS `rsp0` is a dedicated 16 KiB interrupt stack; `iomap_base` is
the TSS size, so user code has no I/O-port access. `ring3_init()` runs
before `idt_init()` (the IDT gates need the new kernel CS `0x08`), and
the `int 0x80` gate was flipped to DPL 3 (`0xEE`).

### SYSCALL MSRs

EFER.SCE is set; STAR = `(0x13<<48)|(0x08<<32)` (SYSCALL CS `0x08` /
SS `0x10`, SYSRET CS `0x23` / SS `0x1B`); LSTAR =
`linux_syscall_entry`; FMASK = `0x600` (clears IF+DF on entry).
Note: EFER.NXE is **not** set — QEMU/OVMF leaves EFER=`0xd01`, so the
CPU ignores the NX bit; the page tables still carry NX bits.

### Page tables

The kernel builds its own CR3: 0..128 MiB identity-mapped with 4 KiB
pages, 128 MiB..4 GiB with 2 MiB pages, and the user mappings on top
with U/S. A single shared PML4, one user process at a time. User stack
is 64 KiB at `0x7FFF0000..0x80000000`; the mmap arena is at
`0x10000000` (256 MiB); the brk heap is capped at 8 MiB. A
`ring3_split_2mb` helper splits a 2 MiB identity page into a 4 KiB
table when a user mapping lands inside the 2 MiB region. x86-64
requires U/S=1 at **every** walk level for a user access, so the
intermediate PML4/PDPT/PD entries covering user ranges carry U/S too
(the 2 MiB identity leaf entries stay supervisor-only).

### Frame allocator

Bump + LIFO free list over the UEFI `EfiConventionalMemory` ranges
passed in `boot_info` (`mem_ranges[32]` + `mem_range_count`). It skips
memory below 1 MiB and everything below `kernel_end` (linker symbol).

### Entering / leaving user mode

`ring3_enter_user(entry, rsp)` (in `ring3_entry.S`) saves the
callee-saved registers, records RSP in `g_ring3_kernel_rsp`, builds an
iretq frame (SS `0x1B`, RSP, RFLAGS with IF, CS `0x23`, RIP=entry),
**zeroes every user general-purpose register**, and executes `iretq`.
Zeroing the registers matters: `_start` copies the entry RDX into R9
(`rtld_fini`), and `__libc_start_main` registers a non-zero `rtld_fini`
as an atexit handler — a leftover kernel value in RDX (e.g. `0x3f8`,
the COM1 port, from serial I/O) made the process jump to `0x3f8` at
exit. A real kernel starts a process with a clean register state.

The SYSCALL handler (`linux_syscall_entry`) first swaps RSP with
`g_ring3_kernel_rsp` (so it runs on the kernel stack), saves all 15
user registers, shuffles the Linux args into the C calling convention
(num=RAX, a1=RDI, a2=RSI, a3=RDX, a4=R10, a5=R8, a6=R9), calls
`linux_syscall_dispatch(num, a1..a6)`, stashes the result in the saved
RAX slot, and either SYSRETs (normal return, RCX=RIP, R11=RFLAGS) or,
when the dispatcher noted an exit, jumps to `ring3_return` (pops the
saved registers and returns to `ring3_run_elf`'s caller).

### Faults

`#PF` (14) / `#GP` (13) stubs push the vector and call
`ring3_fault_handler(vec, err, cr2, cs, rip)`. A ring-3 fault sets exit
code 139 and kills the process via `ring3_return`; a ring-0 fault is a
kernel bug and halts. The fault print includes the page-table entry the
CPU saw for the faulting address (`pte_tr` / `pte_phys` / `pte_flags`).

### ELF loading (`ring3_load_elf`)

Own PT_LOAD walk: per-page frames, file bytes copied, `.bss` zeroed.
A page that is already present only counts as reusable if it is a
**user** page from an earlier (overlapping) segment — the identity map
has the same virtual addresses present as supervisor pages, and
reusing one of those would write segment data into the identity frame.
The initial stack is the Linux ABI layout: argc=1, argv[0]=program
path, envp NULL, auxv AT_PAGESZ / AT_UID / AT_EUID / AT_GID / AT_EGID /
AT_ENTRY / AT_PHDR / AT_PHENT / AT_PHNUM / AT_RANDOM / AT_NULL. AT_RANDOM
is 16 bytes of rdtsc-seeded (not cryptographic) randomness; `getrandom`
in the dispatcher uses the same source.

### `brk` semantics

`brk(addr)` returns the **requested** address (Linux-like) and maps
the page-rounded range. Shrinking does not unmap (documented).

### User-memory access rule

The dispatcher never dereferences a user pointer directly. All user
memory goes through `ring3_translate` + `ring3_phys_to_ptr`, and
`ring3_user_range_ok` checks that every page in the range is present
and user-accessible at every walk level. This is what keeps the host
test honest (it would segfault on a direct dereference of a bad user
address instead of returning `-EFAULT`).

## Syscalls

Implemented in `kernel/drivers/linux_syscall.c`. Numbers are Linux
x86-64 numbers.

### Real implementations

| No. | Name | Behaviour |
|---|---|---|
| 0 | read | memfiles (`/hello.txt`, `/sysinfo.txt`), `/dev/null`, `/dev/zero`; stdin returns EOF |
| 1 | write | fd 1/2 go to the serial output (via the output hook when the self-test captures it) |
| 2 | open | memfiles, `/dev/null`, `/dev/zero` |
| 3 | close | |
| 5 | fstat | memfiles / `/dev/null` / `/dev/zero` |
| 8 | lseek | |
| 9 | mmap | anonymous only; `MAP_FIXED` supported; arena at `0x10000000` |
| 10 | mprotect | |
| 11 | munmap | exact-match only |
| 12 | brk | returns the requested address, maps the range |
| 39 | getpid | returns 1 |
| 60 | exit | notes exit code, returns to the kernel |
| 63 | uname | `Linux` / `fisixos` / `6.0.0-fisix` / `x86_64` |
| 79 | getcwd | `/` |
| 158 | arch_prctl | `SET_FS` / `GET_FS` via the FS_BASE MSR (+ shadow) |
| 218 | set_tid_address | returns 1 |
| 228 | clock_gettime | zeroed timespec |
| 231 | exit_group | notes exit code, returns to the kernel |
| 257 | openat | memfiles, `/dev/null`, `/dev/zero` |
| 262 | newfstatat | |
| 267 | readlinkat | only `/proc/self/exe` → the program path |
| 318 | getrandom | xorshift64 / rdtsc-seeded, **not** cryptographic |

### Stubs returning 0 (sane values, no real effect)

| No. | Name |
|---|---|
| 24 | sched_yield |
| 35 | nanosleep |
| 80 | chdir |
| 96 | gettimeofday (zero) |
| 99 | sysinfo (totalram/freeram from `memory_total_bytes()`) |
| 201 | time (zero) |
| 273 | set_robust_list |
| 293 | — (see note below; this number is `pipe2`, not rseq) |
| 302 | prlimit64 |
| 334 | rseq |

`getuid` / `getgid` / `geteuid` / `getegid` return 0; `getppid`
returns 0.

### Stub errors

| No. | Name | Result |
|---|---|---|
| 16 | ioctl | `-ENOTTY` |
| 169 | reboot | `-EPERM` |

Anything else returns `-ENOSYS` and is logged (straight to COM1,
bypassing the output hook so it never pollutes a captured process
output) with `linux_syscall_last_unimplemented()` recording the number.

**Number correction:** `rseq` is **334** on x86-64, not 293
(293 is `pipe2`). The old `LINUX_SYS_RSEQ 293` in
`deb_linux_syscalls.h` meant the rseq stub never matched the real
rseq call; it is now 334.

## What a static hello actually calls

From `strace` of the test binary (and confirmed by the kernel's own
trace): `brk`, `brk`, `arch_prctl(SET_FS)`, `set_tid_address`,
`set_robust_list`, `rseq` (334), `prlimit64`, `readlinkat(AT_FDCWD,
"/proc/self/exe")`, `getrandom`, `brk` ×3, `mprotect`,
`write(1, "STATIC HELLO\n", 13)`, `exit_group(0)`. All of those are
implemented or stubbed above, which is why it runs to completion.

## Proof

### Host tests (freshly built, 2026-11-10)

```sh
# ring3 test (223 checks, incl. the dynamic-hello section 8).
# The xz core files are required (deb_xz.c references xz_crc32 /
# xz_dec_*); the real deb_embedded.c and zstddeclib.c must NOT be
# linked — tools/ring3_host_stubs.c provides those symbols.
gcc -no-pie -DFISIX_HOST_TEST -I. -Ikernel -Ikernel/drivers -Iboot \
  -o /tmp/ring3_host_test tools/ring3_host_test.c tools/ring3_host_stubs.c \
  kernel/drivers/ring3.c kernel/drivers/linux_syscall.c \
  kernel/lib/fisix_libc.c \
  kernel/drivers/deb.c kernel/drivers/deb_inflate.c \
  kernel/drivers/memory.c kernel/drivers/deb_xz.c kernel/drivers/deb_zstd.c \
  kernel/drivers/xz/xz_crc32.c kernel/drivers/xz/xz_crc64.c \
  kernel/drivers/xz/xz_dec_stream.c kernel/drivers/xz/xz_dec_lzma2.c \
  kernel/drivers/xz/xz_dec_bcj.c
/tmp/ring3_host_test          # 223 checks, 0 failures

# deb test (109 checks) — build command is also in tools/deb_host_test.c
gcc -O1 -g -no-pie -Ikernel/drivers -Ikernel -Iboot tools/deb_host_test.c \
  kernel/drivers/deb.c kernel/drivers/deb_inflate.c \
  kernel/drivers/deb_xz.c kernel/drivers/deb_zstd.c \
  kernel/drivers/deb_embedded.c kernel/drivers/fat.c \
  kernel/drivers/xz/xz_crc32.c kernel/drivers/xz/xz_crc64.c \
  kernel/drivers/xz/xz_dec_stream.c kernel/drivers/xz/xz_dec_lzma2.c \
  kernel/drivers/xz/xz_dec_bcj.c kernel/drivers/zstd/zstddeclib.c \
  -o /tmp/deb_host_test
/tmp/deb_host_test            # 109 checks, 0 failures
```

Logs: `~/workspace/ring3_host_test.log`,
`~/workspace/deb_host_test.log`.

Notes on the host-test build: `/tmp` is a small tmpfs, so compile
with `TMPDIR=~/tmp`; `-no-pie` is required because the stubs fake
`kernel_end` as the absolute symbol `0x200000`. The `ls_inb` /
`ls_outb` serial helpers are no-ops under `FISIX_HOST_TEST` (raw
`inb`/`outb` would fault in Linux userspace). `tools/ring3_host_stubs.c`
also carries never-called link stubs for the FAT/xz/zstd/embedded
dependencies that `deb.c` gained from the concurrent "all the way" job
(the host test never exercises those paths).

### QEMU boot (OVMF), LVGL=0 — PASS

Kernel `879,648` bytes, `FISIX_USE_LVGL=0`, clean rebuild. Serial log
`/tmp/qemu-ring3-serial-lvgl0.log`:

```
[FisixOS] RING3 SELFTEST: embedded .deb installed, pkg_count=1
[FisixOS] RING3 SELFTEST: deb_file_read rc=0 len=785272
[FisixOS] RING3 SELFTEST: static hello staged, len=785272
[FisixOS] RING3 SELFTEST: loading ELF...
[FisixOS] RING3 SELFTEST: ELF loaded, entry=0x401770 brk_base=0x4b2000 ...
STATIC HELLO
[FisixOS] RING3: user process exited, code=0
[FisixOS] RING3 SELFTEST: run returned 0, output='STATIC HELLO
[FisixOS] RING3 SELFTEST: PASS (static Linux ELF ran in ring 3)
```

### QEMU boot (OVMF), LVGL=1 — fixed by the 8 MiB loader cap

Kernel `4,635,624` bytes, `FISIX_USE_LVGL=1`. It used to fault in the
LVGL GUI code during generic boot (`#PF`, RIP in `.data` among the
`gui_win_norm_*` variables) **before** `ring3_init` was reached.
Root cause: the loader's `KERNEL_MAX_BYTES` was 1 MiB, so the
~1.7 MB LVGL=1 kernel was silently truncated and the `.data` it
read was not there. Raising the cap to 8 MiB (`boot/efi_main.c`)
fixed it: the LVGL=1 kernel now boots, runs the static **and**
dynamic self-tests (`STATIC HELLO` and `Hello, world!`, both exit
0), and reaches the GUI. Serial log:
`~/tmp/qemu-ring3-dyn-lvgl1.log`. (The GUI DRAW `#PF` in
`ffs_truncate` seen after the self-test in an earlier LVGL=0 run
is a separate, still-open GUI issue — see `docs/DYNLINK.md` §7.)

## Known limitations (document, don't hide)

- One user process at a time; no scheduler, no signals, no `fork` /
  `execve` / `clone`.
- 4 GiB identity-map cap.
- `munmap` exact-match only; `brk` shrink does not unmap.
- Dynamic linker / glibc: DONE (see `docs/DYNLINK.md`) — a real
  dynamic Debian binary runs in ring 3. Dynamic binaries needing a
  library other than libc, or an unimplemented syscall, still fail
  (see `docs/DYNLINK.md` §7 for the exact blockers).
- IRQ-from-ring-3 frame hazard: `irq_common` assumes a ring-0 frame;
  no IRQ sources are enabled and the PIC is disabled, so this is not
  hit, but it must be fixed before enabling interrupts in ring 3.
- `getrandom` / AT_RANDOM are xorshift64 + rdtsc-seeded, **not**
  cryptographic.
- EFER.NXE is not set (QEMU/OVMF leaves EFER=`0xd01`), so the NX bit
  in the page tables is currently advisory on this firmware.

## Design references (attribution)

- Asher's Rust OS project (`kernel/src/elf.rs`,
  `kernel/src/syscall/mod.rs`): ELF64 validation, PT_LOAD walk, `.bss`
  zeroing, initial-stack layout, `jump_to_user_mode` via iretq
  (CS `0x23` / SS `0x1B`). Ported/adapted to C; all profanity stripped.
- LetsGo-OS (MIT, Copyright (c) 2022 Sansero),
  https://github.com/SanseroGames/LetsGo-OS: `kernel/elfloader.go`
  `LoadAuxVector` (auxv layout) and `userspace.go` `InitUserMode`
  (GDT user segments + TSS). Design reference, not copied verbatim
  (it is 32-bit). MIT notice in `LICENSES/MIT.txt` and
  `LICENSES/THIRD-PARTY.md` §5.

## Bugs found while proving this (fixed)

1. **`.bss` never zeroed** → `g_pkg_count` garbage → `find_pkg` walked
   past the package registry and faulted. Fixed by zeroing
   `[__bss_start, __bss_end)` in `kernel/entry.S` `_start`
   (saving RDI/RBX across the loop so `boot_info` survives) and by
   clamping `find_pkg` / `rebuild_stage` to `DEB_MAX_PACKAGES`.
2. **Intermediate page-table entries lacked U/S** → user instruction
   fetch faulted even though the leaf PTE was correct. U/S is now set
   on every walk level covering user ranges.
3. **NX-bit address mask**: `entry & ~0xFFF` leaves bit 63 (NX) set,
   so translated addresses were NX-tagged. Fixed with
   `RING3_PTE_ADDR_MASK` (`0x000FFFFFFFFFF000`) /
   `RING3_PTE_ADDR_MASK_2MB` (`0x000FFFFFFFE00000`).
4. **Supervisor identity-page reuse**: ELF pages at `0x400000` are
   present as supervisor identity pages; the loader now only reuses a
   page when the existing entry already has U/S.
5. **Dirty user registers at entry** (the `0x3f8` fault): see
   "Entering / leaving user mode" above — all user GPRs are now
   zeroed before `iretq`.
6. **rseq number** was 293 (pipe2); it is 334 on x86-64.
