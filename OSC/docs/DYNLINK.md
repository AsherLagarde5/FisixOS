# FisixOS — Dynamic linker / glibc (Stage 3)

Status: **DONE 2026-11-10.** A real dynamic Debian binary runs in ring 3:
`hello_2.10-5_amd64.deb` prints `Hello, world!` and exits 0, using the
real `ld-linux-x86-64.so.2` and the real `libc.so.6` from a Debian
`libc6` .deb. No custom linker was written — the kernel loads the main
executable and its interpreter, and the real ld.so does relocation,
symbol resolution, and library loading.

Proof (QEMU, TCG, no KVM):
- LVGL=0: `~/tmp/qemu-ring3-dyn-final-lvgl0.log` — `RING3 SELFTEST DYN:
  PASS (dynamic Debian ELF ran in ring 3)`, output `Hello, world!`,
  exit code 0.
- LVGL=1: `~/tmp/qemu-ring3-dyn-lvgl1.log` — same PASS. The 8 MiB
  `KERNEL_MAX_BYTES` cap (see below) also fixed the pre-existing
  LVGL=1 boot fault that used to fire before `ring3_init`.
- Static hello still passes in the same runs (`STATIC HELLO`, exit 0).
- Deb host test: 109 checks, 0 failures (`~/tmp/deb_host_test.log`).
- Ring3 host test: 223 checks, 0 failures
  (`~/tmp/ring3_host_test.log`), including section 8 (dynamic
  load + full syscall replay of the dynamic hello trace).

## 1. Design: run the real ld-linux

The kernel does not implement a linker. For a dynamic ELF it:

1. Reads `PT_INTERP` (e.g. `/lib64/ld-linux-x86-64.so.2`).
2. Resolves the interpreter with `deb_resolve_lib_path()` (see §4)
   and loads it at `RING3_DYN_INTERP_BASE` (`0x50000000`).
3. Loads the main executable (PIE) at `RING3_DYN_MAIN_BASE`
   (`0x40000000`).
4. Builds the stack with auxv describing the **main** executable
   (`AT_PHDR`/`AT_ENTRY`/`AT_PHNUM` = main exe), plus `AT_BASE` =
   interpreter base (dynamic only).
5. Jumps to the **interpreter's** entry with all GPRs zeroed
   (`RDX = 0` = NULL `rtld_fini`, so `_start` does not register a
   bogus atexit handler).

ld.so then opens `libc.so.6` (and any other `DT_NEEDED` library) via
the kernel's `openat`/`read`/`pread64`/`mmap` syscalls, maps it,
relocates it, runs its initializers, and transfers control to the
main executable's entry. The kernel never parses `DT_NEEDED`,
`DT_SYMTAB`, `DT_STRTAB`, or relocations itself.

Load bases (`kernel/drivers/ring3.h`):
- main PIE: `0x40000000`; interpreter: `0x50000000`.
- brk grows from the end of the main executable.
- mmap arena: `0x10000000` (256 MiB); user stack top: `0x7FFF0000`
  (stack built down from `0x7ffffd00`).

Auxv (`kernel/drivers/ring3.c`):
- `AT_PHDR`, `AT_ENTRY`, `AT_PHNUM` always describe the main exe.
- `AT_BASE` = interpreter base, dynamic only.
- **`AT_HWCAP = 0`** (and `AT_HWCAP2 = 0`): glibc then uses generic
  IFUNCs. Claiming AVX/SSE the CPU lacks would fault with #UD.
- `AT_CLKTCK = 100`, `AT_SECURE = 0`, `AT_EXECFN = argv[0]`,
  `AT_PAGESZ = 4096`, `AT_UID`/`AT_EUID`/`AT_GID`/`AT_EGID = 0`,
  `AT_RANDOM` (16 bytes on the stack).

## 2. The libc: Debian trixie libc6 2.41 (not bookworm 2.36)

`hello_2.10-5` requires `GLIBC_2.38`. The bookworm `libc6`
(2.36-9+deb12u14) does **not** provide it, so the dynamic hello
failed at ld.so's version check:

    /usr/bin/hello: /lib/x86_64-linux-gnu/libc.so.6: version
    `GLIBC_2.38' not found (required by /usr/bin/hello)

The embedded libc is therefore **Debian trixie `libc6`
2.41-12+deb13u4** (`debs/libc6_2.41-12+deb13u4_amd64.deb`,
2,846,580 bytes, `data.tar.xz`). glibc 2.41 provides `GLIBC_2.38`
(it is backward compatible — newer glibc provides all older version
symbols). The bookworm .deb was moved out of `debs/` to
`~/tmp/old_libc6_bookworm/` (not deleted) so `tools/embed_deb.py`
does not embed both.

Trixie also changed the library layout (usrmerge): libraries live
under `/usr/lib/x86_64-linux-gnu/` and `/usr/lib64/`, not
`/lib/x86_64-linux-gnu/` and `/lib64/`. See §4.

Embedded .debs (`tools/embed_deb.py`, regenerated
`kernel/drivers/deb_embedded.c`, 11.8 MB):
- `hello_2.10-5_amd64.deb` (53,228 bytes)
- `libc6_2.41-12+deb13u4_amd64.deb` (2,846,580 bytes)
- `test-fisixapp.deb` (340,832 bytes, static hello)
- Staged total ≈ 13.8 MB, under the 16 MiB stage pool.

## 3. Syscalls added for the dynamic path

`kernel/drivers/linux_syscall.c` (numbers in
`kernel/drivers/deb_linux_syscalls.h`):

- **`writev` (20)** — ld.so prints its errors via `writev`, so
  without it the reason for a failure was invisible. Implemented
  like `write` (fd 1/2 only, serial output): reads each
  `{base, len}` iovec from user memory (byte-wise via
  `ring3_translate`, so a straddling page works), `iovcnt` capped
  at Linux's `UIO_MAXIOV` 1024, returns total bytes written.
- **`pread64` (17)** — ld.so reads ELF headers / sections by offset.
- **`access` (21)** — returns `-ENOENT` (no `/etc/ld.so.preload`).
- **`rt_sigaction` (13), `rt_sigprocmask` (14), `madvise` (28),
  `futex` (202), `gettid` (186)** — return 0 (no-op stubs).
- **`statx` (332)** — explicitly `-ENOSYS`; glibc falls back to
  `newfstatat`.

File-backed `mmap` (see `docs/RING3.md`): ld.so maps libc with a
`PROT_NONE`/`PROT_READ` reservation, then `MAP_FIXED` segments plus
an anonymous bss. The kernel copies file bytes at map time (no page
cache), rounds the file offset down to the page (ELF invariant
`vaddr ≡ offset (mod 4096)` keeps bytes aligned), and rejects a
`MAP_FIXED` pair whose page offsets differ with `-EINVAL`.

Other behaviour the dynamic path depends on:
- `fstat(1/2)` returns a char-device stat.
- `close(0/1/2)` returns 0 (glibc's `close_stdout` fails the
  program with exit 1 if `close(1)` errors).
- `rseq` returns 0.

## 4. Path resolution: `/lib64` alias and usrmerge fallback

`deb_resolve_lib_path()` (`kernel/drivers/deb.c`) is used for the
interpreter and for `openat` (via `ls_open_resolved`):

- `/lib64/ld-linux-x86-64.so.2` → `/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2`
  (and `/usr/lib64/ld-linux-x86-64.so.2` → the same). The tar walker
  skips symlinks, so the `/lib64` spelling is never staged; the
  rewrite points at the real file.
- **usrmerge fallback:** if a `/lib/...` path is not staged, the
  same path under `/usr/lib/...` is tried. Trixie stages libraries
  at `/usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2` and
  `/usr/lib/x86_64-linux-gnu/libc.so.6`; without this fallback the
  interpreter lookup failed with `interpreter not installed:
  /lib64/ld-linux-x86-64.so.2`. (ld.so itself also tries
  `/usr/lib/...` for `DT_NEEDED`, so `libc.so.6` would have been
  found by ld.so's own fallback; the kernel's interpreter lookup
  is the one that needed the fallback.)

## 5. Bugs found and fixed in this stage

1. **`deb_pkg_t` stack overflow → #GP in `deb_install` (libc6).**
   `sizeof(deb_pkg_t)` is 72,184 bytes (512 files × 140 bytes) but
   the kernel stack is 64 KiB (`.skip 65536` in `kernel/entry.S`).
   `deb_install` allocated the whole struct on the stack, overflowing
   by 6,648 bytes into `.rodata`/`.data` and corrupting globals,
   which produced a wild jump into `linux_syscall_dispatch` with
   ASCII (`"acol/era"`) in a register. The host test passed because
   the host stack is 8 MB. Fix: `deb_pkg_t pkg;` →
   `static deb_pkg_t pkg;` in `deb_install` and in `deb_info`
   (single-threaded, non-reentrant, re-zeroed on every call), and
   the kernel stack was raised to 128 KiB (`.skip 131072`) as
   defense-in-depth.
2. **32-bit `AT_FDCWD` in `openat`/`newfstatat`/`readlinkat`.**
   ld.so passes `AT_FDCWD` as a 32-bit value, zero-extended
   (`0x00000000FFFFFF9C` = 4294967196). The check
   `(int64_t)a1 != -100` never matched, so every `openat` returned
   `EBADF` (ld.so: `libc.so.6: cannot open shared object file:
   Error 9`). Fix: `(int32_t)a1 != -100` in all three sites —
   Linux truncates dirfd to 32-bit `int`.
3. **SYSCALL entry `a6` (the 6th argument) was always 0.**
   `ring3_entry.S` pushed the saved user `r9` (a6) and then a dummy
   `$0` for alignment — but the dummy landed in the 7th-argument
   slot (8(%rsp) in the callee), so `linux_syscall_dispatch`
   received `a6 = 0`. Every 6-argument syscall lost its last
   argument; for `mmap` that is the file offset, so ld.so's
   `MAP_FIXED` for libc's last segment mapped file offset 0
   instead of `0x1cf000`. The guest's dynamic-section bytes at
   `0x101d2b60` were therefore file offset `0x3b60` (off by exactly
   `0x1cf000`), ld.so's parse found no `DT_STRTAB`, and the later
   symbol lookup faulted on NULL+8 (`#PF cr2=0x8 rip=0x500124a7`,
   `mov 0x8(%rax),%r11` reading `l_info[DT_STRTAB]->d_ptr`).
   Fix: push the dummy **first**, then `a6` at `80(%rsp)` (the
   offset shifts by 8 after the dummy push). Verified in the
   binary: `push $0x0; push 0x50(%rsp); call linux_syscall_dispatch`.
   The int 0x80 entry (`syscall_entry.S`) is unaffected — it uses
   the separate `syscall_dispatch` with 6 register args, no stack
   argument.
4. **pread64 a3/a4 swap** (fixed earlier in this stage): count is
   a3, offset is a4.
5. **Stack layout overflow**: auxv grew to 19 pairs and overwrote
   argv[0]; `sp_base` moved from TOP-0x200 to TOP-0x300.

## 6. What runs now

- **Dynamic Debian `hello_2.10-5`** (PIE, needs `ld-linux` +
  `libc.so.6`): prints `Hello, world!`, exit 0. This is the first
  dynamic binary to run in FisixOS.
- **Static Linux ELF** (test-fisixapp static hello): still passes
  (`STATIC HELLO`, exit 0) in the same boot.
- Any dynamic binary whose `DT_NEEDED` libraries are all in the
  embedded libc6 .deb (i.e. libc only, for now) and whose syscalls
  are in the implemented set should run the same way. Not yet
  tested beyond hello.

## 7. What still does not run / exact blockers

- **Dynamic binaries needing a library other than libc** (e.g.
  `libm.so.6`, `libgcc_s.so.1`, `libstdc++.so.6`): no such .deb is
  embedded, so `openat` returns `ENOENT` and ld.so fails with
  `cannot open shared object file`. Blocker: embed the needed
  .deb (e.g. `libgcc-s1`, `libstdc++6`) and re-run
  `tools/embed_deb.py`. No kernel change is expected.
- **Dynamic binaries needing an unimplemented syscall**: the
  kernel prints `LINUX SYSCALL UNIMPLEMENTED <n>` and returns
  `-ENOSYS`. Which syscalls a given binary needs can be found
  with `strace` on the host. Blocker: implement that syscall in
  `linux_syscall.c`.
- **GUI Debian apps** (LVGL bridge): still the `deb_gui` bridge
  path, not real X11/Wayland. Unchanged.
- **Ring3 host test rebuild — RESOLVED 2026-11-10.** The build
  command in `docs/RING3.md` now includes the xz core files; the
  real `deb_embedded.c` / `zstddeclib.c` must NOT be linked
  (the stubs in `tools/ring3_host_stubs.c` provide those
  symbols). Section 8 was also updated for trixie libc6 2.41
  (libraries under `/usr/lib/...`, libc.so.6 1,995,216 bytes,
  ld-linux 225,672 bytes, text LOAD at 0x28000, rodata LOAD at
  0x18b000 — the old bookworm values left `libc_bytes`
  uninitialized and segfaulted the test). Result: 223 checks,
  0 failures (`~/tmp/ring3_host_test.log`).

## 8. Self-test form (final)

`ring3_selftest()` installs the embedded .debs one by one and
prints each result (`RING3 SELFTEST: embedded deb <i> len=<len>
rc=<rc> err='<err>'`), because `deb_install_embedded()` swallows
the per-package error. After the loop it calls
`deb_embedded_mark_done()` (`kernel/drivers/deb.c`, new), so the
terminal's later `deb_install_embedded()` (gui.c:1033) is a no-op
and does not re-decompress all three .debs under TCG.

The fault handler (`ring3_fault_handler`, `kernel/drivers/ring3.c`)
dumps the saved registers plus, when the faulting `RBP` is an
ld.so link_map, `l_addr` (+0x0), `l_ld` (+0x10),
`l_info[DT_STRTAB]` (+0x68), and the first 4 dynamic entries at
`l_ld`. It only prints on a fault. Kept deliberately — it was
essential for diagnosing the NULL `DT_STRTAB` fault above.

## 9. Files changed in this stage

- `kernel/drivers/ring3_entry.S` — SYSCALL entry a6/dummy push
  order fix (§5.3).
- `kernel/drivers/ring3.c` — dynamic ELF load (PT_INTERP,
  main+interp bases, AT_BASE/HWCAP auxv), `ring3_selftest_dynamic()`,
  self-test per-deb install loop + `deb_embedded_mark_done()`,
  fault-handler register/link-map/dynamic-section dump.
- `kernel/drivers/ring3.h` — auxv constants, `RING3_DYN_MAIN_BASE` /
  `RING3_DYN_INTERP_BASE`, `interp_base`/`main_entry` in
  `ring3_proc_t`, fault-handler `regs` parameter.
- `kernel/drivers/linux_syscall.c` — `writev`, `pread64`,
  `access`, `rt_sigaction`/`rt_sigprocmask`/`madvise`/`futex`/
  `gettid` stubs, `statx` → `-ENOSYS`, 32-bit `AT_FDCWD` casts,
  file-backed mmap / `MAP_FIXED` / partial `munmap`, fd struct
  (`LS_FD_DEBFILE`), `fstat(1/2)` char device, `close(0/1/2)` → 0.
- `kernel/drivers/deb_linux_syscalls.h` — new syscall numbers.
- `kernel/drivers/deb.c` — `static deb_pkg_t` in `deb_install` /
  `deb_info` (§5.1), `deb_path_matches_abs()`,
  `deb_file_find_by_path()`, `deb_resolve_lib_path()` with the
  `/lib64` alias and the usrmerge fallback (§4),
  `deb_embedded_mark_done()`, `deb_run()` runs `DEB_ELF_DYNAMIC`.
- `kernel/drivers/deb.h` — `DEB_MAX_FILES_PER_PACKAGE` 256→512,
  `DEB_STAGE_POOL_SIZE` 4→16 MiB, new resolver declarations.
- `kernel/entry.S` — kernel stack 64 KiB → 128 KiB.
- `boot/efi_main.c` — `KERNEL_MAX_BYTES` 1 MiB → 8 MiB.
- `debs/libc6_2.41-12+deb13u4_amd64.deb` — new (trixie libc6).
  `debs/libc6_2.36-9+deb12u14_amd64.deb` moved to
  `~/tmp/old_libc6_bookworm/` (superseded, not deleted).
- `kernel/drivers/deb_embedded.c` — regenerated (trixie libc6).
- `tools/embed_deb.py` — identifier sanitization (any
  non-`[A-Za-z0-9_]` char → `_`).
- `tools/ring3_host_test.c` — section 8 (dynamic load checks +
  full syscall replay of the dynamic hello trace); argv[2]/argv[3]
  for the hello/libc6 debs.
- `tools/ring3_host_stubs.c` — removed the five xz stubs (real
  vendored xz decoder is now linked).
- `Makefile` — LVGL flag stamp (`kernel/.lvgl-flag`) so flipping
  `FISIX_USE_LVGL` rebuilds flag-dependent objects.

Kernel sizes (2026-11-10, final): LVGL=0 3,787,858 bytes;
LVGL=1 4,635,624 bytes. Both under the 8 MiB loader cap.
`make all`: PASS, `BOOTX64.EFI` 300,347 bytes.
