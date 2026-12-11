# Flame — run FisixOS .fse files natively on your computer

Flame is a compatibility layer for FisixOS `.fse` files. It runs
them natively — no VM, no emulator, no booting FisixOS — on:

- **macOS** (Intel native; Apple Silicon under Rosetta 2, see below)
- **Windows** (x86-64, built with MinGW-w64)
- **Linux: Debian, Mint, Ubuntu, Kali** (and any other x86-64 Linux)

A `.fse` is a 64-byte FSE1 header + flat x86-64 code, linked to
run at 0x300000, entry `int fse_main(fisix_api_t *api)` (API v3,
`boot/fse.h`). Flame maps that code at 0x300000, builds a host
version of the API table, and calls it like the FisixOS loader
would. The API is fully implemented on the host: print, numbers,
blocking and non-blocking keys, sleep, clear screen, host time,
and file I/O.

## Build

```sh
# Linux / macOS
./build.sh

# Windows (MinGW-w64 gcc only — MSVC cannot build Flame, see below)
build.bat
```

## Run

```sh
./flame clipong.fse
./flame hello.fse --root ./flame-files
./flame --help
```

Keys go straight to the `.fse` (W/S/Q in CliPong, etc.).
Ctrl-C exits. Flame's exit code is the `.fse`'s exit code.

## Files are sandboxed

A `.fse`'s file calls (`file_read`, `file_write`, `file_delete`,
`dir_list`, …) are limited to `--root` (default: the current
directory). Absolute paths and `..` are rejected, so a `.fse`
cannot touch files outside its root. That is stricter than
FisixOS itself — on your real computer, do not hand a `.fse`
your whole home directory.

## What works, what does not

- **Works:** any `.fse` written against API v1–v3, in C
  (`tools/fisix-gcc`) or Rust (`tools/rust-fse/`). Verified here
  on Linux, 7/7 in `tests/test.sh`: `hello.fse` (Rust),
  `clipong.fse` (Rust), `browsy.fse`, `nano.fse`, `pathify.fse`,
  `reterm.fse` (all exit 0 with scripted keys), plus the
  `--root` sandbox run.
- **The .bss trap (found while building Flame, 2026-12-07):**
  `.fse` files carry no `.bss` size — `objcopy -O binary`
  drops NOBITS sections, so `code_size` stops where `.bss`
  starts. FisixOS works anyway because UEFI memory is flat
  and unprotected. A host OS pages memory, so the C apps
  (browsy 8,512 B of `.bss`, nano 8,288 B, pathify 2,304 B,
  reterm 5,152 B) segfaulted on their first global write
  under Flame. Flame maps 64 KiB of extra zeroed memory
  after the code for `.bss`. A future header revision could
  carry a real bss size in a reserved field instead.
- **Enter is translated:** Flame turns LF (10) into CR (13)
  in `read_key`, because FisixOS apps check for 13 and a pipe
  sends 10. A real terminal already sends 13 for Enter.
- **Arrow keys are not translated.** Flame passes keyboard bytes
  through as-is; an arrow key arrives as Esc, which some `.fse`
  programs treat as quit. WASD-style controls work. A PS/2
  scancode translation layer is a future step, not in v1.0.
- **macOS Apple Silicon:** x86-64 `.fse` files cannot run
  ARM64-natively, so this C Flame runs under Rosetta 2
  (`arch -x86_64 ./flame …`, or build Flame itself as x86-64
  with `./build.sh x86_64`). Intel Macs are native. But
  **AArch64 `.fse` files now exist** (arch field in the header,
  `boot/fse.h`) and run natively on Apple Silicon under
  Flame-Go's arm64 build — no Rosetta. This C Flame refuses
  them with a message saying so.
- **Windows:** must be built with MinGW-w64 gcc. `.fse` code
  uses the System V calling convention (first arg in RDI);
  Windows C code uses the Microsoft convention (first arg in
  RCX). MinGW gcc understands `__attribute__((sysv_abi))`, which
  Flame uses for its API functions and the `fse_main` call.
  MSVC has no such attribute, so an MSVC build would pass the
  API pointer in the wrong register and crash. Windows on ARM64
  needs x64 emulation, same as Apple Silicon.
- **Windows/macOS builds are not host-tested here** — this VM
  is Linux only. They are written against the documented
  platform APIs (VirtualAlloc / `_getch` / `_kbhit` on Windows,
  `mmap` / termios on macOS) and need a real-machine test run
  before anyone trusts them. If you test one, tell Luna and
  the status line above gets updated.

## Layout

```
tools/flame/
  src/flame.c     the whole layer, one portable C file
  build.sh        Linux / macOS build
  build.bat       Windows build (MinGW-w64)
  tests/test.sh   build + run every shipped .fse on this host
```

## Status

- v1.0.0, 2026-12-07. Linux host-tested: **7/7 in `tests/test.sh`**
  (hello + clipong in Rust, browsy/nano/pathify/reterm in C,
  all exit 0, plus the `--root` sandbox run).
  macOS and Windows: written, not yet run on a real machine.
- **Multi-arch (2026-12-07):** this C Flame is x86-64 only.
  It checks the `.fse` header's arch field (`reserved[0]`)
  and refuses AArch64 / RISC-V 64 files with a message
  pointing at Flame-Go instead of executing the wrong machine
  code. ARM `.fse` files run natively under Flame-Go's arm64
  build — no Rosetta needed. See `../flame-go/README.md`.
- Flame supersedes the quick test harness `tools/fse_host_run.c`
  (same idea, Linux-only, no file I/O, no sandbox, no Windows).
  That file is kept for now; Flame is the supported runner.
