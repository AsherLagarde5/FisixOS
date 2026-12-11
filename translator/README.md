# fx86 — x86_64 → ARM64 dynamic translator for Apple Silicon

A separate project from the main FisixOS x86 kernel (which stays x86).
fx86 lets x86_64 FisixOS code and x86_64 programs run on ARM64 chips —
Apple M-series and the A16 (Asher notes a single Mac uses an A16) —
by translating x86 instructions to native ARM64 machine code at
runtime, while the translator stays resident the whole time.

> **Status:** works on emulated ARM64 (QEMU). **NOT tested on a real
> M-series or A16 Mac** — do not claim real-Mac execution until that
> is done.

## What it is

- **Dynamic binary translation (DBT)** of x86_64 basic blocks into
  native AArch64 machine code, held in a translation cache and
  executed directly, with a **C interpreter as fallback** for any
  instruction the translator does not cover. The translator stays
  resident for the whole run; every x86 instruction passes through
  it (translated block or interpreter). It is transparent: x86 code
  goes in, ARM64 code comes out, the guest never sees the translator.
- **Semi-boot from ISO:** the translator is the UEFI application
  `EFI/BOOT/BOOTAA64.EFI` on an El Torito ISO. The firmware boots
  straight into it, it runs the x86 guest code, and it stays resident
  — the guest never takes over the machine. That is the whole point:
  x86 FisixOS / x86 apps run on ARM chips while the translator sits
  in the middle.
- Guest model: flat 1 MiB RAM, binary loaded at guest `0x10000`,
  initial RSP `0x80000`. Guest syscalls (Linux x86_64 ABI): 0 read
  (returns 0), 1 write (fd 1/2 → host console), 60 exit. Anything
  else returns `-ENOSYS`.
- Flags are stored canonically as **ARM NZCV** (bits 31:28 of
  `cpu->nzcv`) for both translator (MSR/MRS NZCV) and interpreter
  (which computes N/Z/C/V in ARM terms; x86 JB "CF=1/borrow" is ARM
  LO "C=0").
- Register map (x86→ARM): RAX x19, RCX x20, RDX x21, RBX x22,
  RSP x23, RBP x24, RSI x25, RDI x26, R8 x27, R9 x28, R10 x9,
  R11 x10, R12 x13, R13 x14, R14 x29, R15 x15; x18 = `fx_cpu*`;
  scratch x11/x12/x16/x17. A trampoline (`src/trampoline.S`)
  saves/restores all host callee-saved registers around a generated
  block; a block returns the next guest RIP in x0.

## Instruction coverage (actually implemented)

Decoder + translator + interpreter cover:

- MOV (reg/reg, reg/mem, mem/reg, reg/imm, mem/imm; 32- and 64-bit;
  MOV r/m,imm via 0xC7), MOVSXD, MOVZX (byte/word, reg/mem, via
  0x0F 0xB6/0xB7), LEA (incl. RIP-relative, SIB)
- ADD / SUB / CMP / AND / OR / XOR / TEST (reg/reg, reg/mem,
  mem/reg, reg/imm8/imm32 via 0x83/0x81, and accumulator/imm32
  via 0x05/0x0D/0x25/0x2D/0x35/0x3D/0xA9)
- IMUL (two-operand 0x0F 0xAF; three-operand imm32 0x69 / imm8 0x6B)
- INC / DEC, SHL / SHR / SAR (imm8 and by CL)
- PUSH / POP (reg, imm)
- JMP (rel8/rel32, reg, **mem**), Jcc rel8/rel32 (all except P/NP — parity),
  CALL (rel32, reg, **mem**), RET, NOP, HLT, SYSCALL
- ModRM/SIB incl. RIP-relative, disp8/disp32, SIB scale/index,
  REX.W/R/X/B
- **PE32+ loading** (`src/pe_loader.c`): a real x86_64 UEFI PE
  application (the format of Windows `bootmgfw.efi`) loads into
  guest RAM with section copy and base relocations, and runs with
  a guest UEFI environment (`src/uefi_guest.c`): System Table,
  ConOut OutputString, BootServices AllocatePages / FreePages /
  GetMemoryMap / AllocatePool / FreePool / ExitBootServices /
  Stall / CopyMem / SetMem / CalculateCrc32. The guest calls them
  through function pointers, like real UEFI code. See
  `docs/WINDOWS.md` — this is Stage 1 of booting Windows, not
  Windows booting.
- **Guest paging** (`src/core.c`, Stage 2): CR0/CR2/CR3/CR4/CR8,
  EFER, GDTR/IDTR, 4-level page-table walker with a 64-entry TLB
  (2 MiB / 1 GiB large pages translated, not TLB-cached). Every
  guest memory access — interpreter and translated code alike —
  goes through VA->PA translation when CR0.PG is set; unmapped
  or read-only-write faults set `fault_pending` for delivery (see
  below), they no longer halt outright. MOV to/from CR is
  translated (block-ending host call); LGDT/LIDT, WRMSR/RDMSR
  (EFER), INVLPG, CLTS, SMSW/LMSW decode + interpret only.
- **Interrupts / exceptions** (`src/core.c`, Stage 3): IDT delivery
  (`fx_deliver_exception`) — 16-byte interrupt/trap gates, frame
  push (RFLAGS/CS/RIP + error code), IF cleared for interrupt
  gates, IRET restores NZCV + IF. Page faults deliver vector 14
  with CR2 = the faulting address and the faulting instruction
  re-executed after IRET (demand paging works). Local APIC timer
  via WRMSR (APIC_BASE/SVR/LVT Timer/Initial Count/Divide),
  counted down once per run-loop iteration, delivered at block
  boundaries when IF is set. STI/CLI, INT imm8, INT3, IRETQ are
  decoded, interpreted, and translated (block-ending host calls).

**Not covered** (decode returns 0 → interpreter halts with a message
if actually executed; untranslatable instructions fall back to the
interpreter one step at a time): 8-bit/16-bit ops, ADC/SBB, one-operand
IMUL/MUL/DIV (0xF7), SSE/FPU, string ops, interrupts, segmentation,
the 0x66 prefix (except on 0x0F 0x01 group 7, where it is harmless),
and everything else.

Known translator approximations (interpreter is exact):

- MOV/LDR/STR/address arithmetic never set flags; ADD/SUB/CMP use
  ADDS/SUBS; AND uses ANDS; OR/XOR use ORR/EOR + TST.
- **INC/DEC use ADDS/SUBS #1 and clobber CF** (x86 preserves CF — a
  Jcc on CF after INC/DEC in the same block reads the wrong carry).
- Shifts set N/Z via TST but C/V are approximate in translated code.
- IMUL sets N/Z via TST and clears C/V in translated code — correct
  when the product fits in the destination (the common case); on
  overflow the interpreter sets CF/OF exactly, translated code does not.
- Jcc P/NP (parity) is not translatable; memory shifts are not
  translated.
- Paged mode is correct but slow: every memory access calls the
  translation helper, and an access that crosses a page boundary
  is translated only for its first page. Guest RAM is still a
  flat 1 MiB (the 2 GiB sparse RAM is Stage 2 remainder).
- The RFLAGS pushed in an interrupt frame has CF approximated from
  ARM C (wrong after SUB/CMP, where ARM C = NOT x86 CF); PF/AF
  read 0. Instruction-fetch #PFs do not set the I/F bit (bit 4)
  in the error code.
- A faulting PUSH/CALL/RET in translated code does not roll RSP
  back before the #PF retry (the interpreter does); the retry
  then decrements RSP a second time. A faulting MOV/ALU load or
  store is clean in both paths.
- #UD delivery is not done: an undecodable instruction still halts
  with exit 0xFD instead of delivering vector 6. APIC MMIO
  (0xFEE00000) is not implemented — the timer is MSR-only. HLT
  does not wake on an interrupt.

## Performance expectations

This is a straightforward DBT with a small block cache and no
optimising JIT: expect roughly **5–20× slower than native ARM64**
for ordinary integer code (translation cost amortised over repeated
blocks; hot loops run near-native speed once translated, cold code
pays decode + emit per block). The interpreter fallback is far
slower (roughly 50–100×). There is no SIMD, no vectorisation, no
register allocation beyond the fixed map above, and no block
chaining. It is a working translator, not a fast one.

## What still does not translate / run

- Everything listed under "Not covered" above.
- Real FisixOS: the kernel is a bare-metal x86 OS (paging, IDT,
  drivers, GUI) — fx86 currently runs flat x86_64 Linux-ABI
  binaries and small x86_64 UEFI PE applications, not the FisixOS
  kernel itself. Booting the real kernel needs a guest page-table
  model, interrupt/exception emulation and device emulation on top
  of this translator.
- Windows: does NOT boot yet. Stage 1 (run a real x86_64 UEFI PE
  app) is done; Stages 2-5 (guest paging/MMU, interrupts/APIC,
  disk + NTFS, winload + kernel) are NOT DONE. See
  `docs/WINDOWS.md` for the staging plan and the honest status
  of each stage.
- No real M-series / A16 Mac test yet.
- The UEFI app's mini `vsnprintf` is cosmetically wrong for
  `%02x`/`%08x`/`%zu`/`%lld` (prints e.g. "2x", "u", "lld") — trace
  output only, no hang.

## Layout

```
translator/
  Makefile                 host / arm / tests / check-encodings /
                           baremetal / uefi / iso / clean / all
  LICENSE                  GPLv2 (same as FisixOS)
  README.md                this file
  ATTRIBUTION.md           prior art and licences
  src/                     fx86.h, decode.c, arm64_emit.{h,c},
                           translate.c, core.c (CPU, interpreter,
                           syscalls, dispatcher, cache), main.c
                           (Linux harness), trampoline.S, pe_loader.c
                           (PE32+ loader), uefi_guest.c (guest UEFI
                           environment)
  tests/                   test1_sum, test2_hello, test3_call,
                           test4_logic, test5_imul_movzx (.s sources
                           + .bin), test6_pe (.s + .bin + .efi, a real
                           x86_64 UEFI PE app), test7_paging,
                           test8_pagefault, test9_timer,
                           test10_pf (.s + .bin),
                           check_encodings.c,
                           ref_enc.s, compare_encodings.py
  baremetal/               start.S, link.ld, baremetal.c (PL011
                           UART, mini libc), test*_bin.h
  uefi/                    uefi.h (hand-written minimal EFI defs),
                           uefi_main.c, mini_stdio.{c,h},
                           test*_bin.h, BOOTAA64.EFI, BOOTAA64.elf
  scripts/                 bin2h.py, make_iso.sh,
                           patch_pe_subsystem.py (PE header fixups)
  docs/                    WINDOWS.md (staging plan for booting
                           Windows: what is done, what is not)
  logs/                    proof logs (see below)
  fx86                     x86_64 host binary
  fx86-aarch64             ARM64 Linux binary
  baremetal/fx86_kernel.elf
  fx86.iso                 El Torito EFI ISO (17,438,720 bytes)
```

## Build and run

Needs: `gcc`, `aarch64-linux-gnu-gcc`, `qemu-system-aarch64`,
`qemu-user` (`qemu-aarch64`), `xorriso`, `mtools`, `dosfstools`.
Firmware for the ISO test: `/usr/share/AAVMF/AAVMF_CODE.fd` +
`AAVMF_VARS.fd` (or `/usr/share/qemu-efi-aarch64/QEMU_EFI.fd`).

```
make all                # host + ARM64 Linux binaries
make tests              # build the 10 test binaries (run them with
                        # ./fx86 or qemu-aarch64 ./fx86-aarch64;
                        # test6 is a .efi, auto-detected as PE)
make check-encodings    # emitter vs aarch64 gas: must print PASS
make baremetal          # bare-metal kernel (qemu -machine virt)
make uefi               # BOOTAA64.EFI (UEFI app)
make iso                # fx86.iso (El Torito, EFI)
make clean
```

Run the ARM64 Linux binary under qemu-user:

```
qemu-aarch64 -L /usr/aarch64-linux-gnu ./fx86-aarch64 tests/test1_sum.bin
# exit code 55; --trace prints each x86 insn and its ARM64 words
```

Run bare metal (ends in an infinite `wfi` loop by design — kill it
with Ctrl-C / timeout; rc=124 from timeout is expected):

```
qemu-system-aarch64 -machine virt -cpu cortex-a57 -m 256 -nographic \
  -kernel baremetal/fx86_kernel.elf
```

Boot the ISO under AAVMF (needs -m 4096: the image loads at
0x100000000; with -m 512 / plain `-cdrom` the firmware fails to
load the El Torito image — use the explicit scsi-cd drive below):

```
cp /usr/share/AAVMF/AAVMF_VARS.fd /tmp/AAVMF_VARS_fx86.fd
qemu-system-aarch64 -machine virt -cpu cortex-a57 -m 4096 \
  -drive if=pflash,format=raw,file=/usr/share/AAVMF/AAVMF_CODE.fd,readonly=on \
  -drive if=pflash,format=raw,file=/tmp/AAVMF_VARS_fx86.fd \
  -drive file=fx86.iso,format=raw,if=none,id=cd0,readonly=on \
  -device virtio-scsi-pci,id=scsi0 -device scsi-cd,drive=cd0 -nographic
```

(With `/usr/share/qemu-efi-aarch64/QEMU_EFI.fd` as `-bios` instead of
the pflash drives, the same `-m 4096` + scsi-cd invocation works.)

## Proof (all verified 2026-11-10, on this VM)

- **Emitter encodings: PASS** — all 61 emitted ARM64 words match
  aarch64 gas output (`make check-encodings`), including the new
  MUL / UBFM / LDRB / LDRH emitters.
- **Host x86_64** (`./fx86 tests/*.bin`, `./fx86 tests/test6_pe.efi`):
  test1 exit 55, test2 "HELLO FROM X86" + exit 42, test3 exit 42,
  test4 exit 50, test5 exit 77, test6 "HELLO FROM PE" + exit 0,
  test7 exit 88 (paging), test8 exit 254 (#PF, no IDT so it halts),
  test9 exit 89 (APIC timer: the handler ran ~6675 times),
  test10 exit 90 (demand-paging #PF handler: one fault at level 3,
  page mapped on demand, CR2 checked). Note the host binary always
  runs the interpreter (it cannot execute ARM64 code), so the
  "insns interpreted" counts are large there — that is the harness,
  not a failure. Log: `logs/host_run8.log`.
- **ARM64 Linux under qemu-aarch64**: Stage 1-2 verified earlier
  (test1-8, see `logs/arm_runs7.log` — lost in the VM replacement,
  results recorded above). **Stage 3 has NOT run on ARM yet:** the
  VM replacement wiped `aarch64-linux-gnu-gcc` and QEMU, so
  `make arm` fails. The translated STI/CLI/INT/IRET host calls,
  the paged fault epilogues, and tests 9-10 are written and wired
  but unproven on ARM until the toolchain is back.
- **Bare-metal ARM64, no OS** (`-kernel baremetal/fx86_kernel.elf`):
  banner + all 8 Stage 1-2 tests PASS, "fx86 bare-metal: ALL TESTS
  PASSED". Log: `logs/baremetal_run7.log`. **Stage 3 (tests 9-10)
  has NOT run bare-metal yet** — same missing toolchain, and the
  bare-metal ELF cannot even be rebuilt right now.
- **UEFI ISO boot under AAVMF** (`fx86.iso`): the firmware loads
  `BOOTAA64.EFI` from the CD and runs it; the app prints
  "fx86 UEFI boot: translator resident, booted from ISO" and all
  6 Stage-1 tests PASS, "fx86 UEFI: ALL TESTS PASSED".
  Log: `logs/uefi_boot15.log`. The ISO is 17,408,000 bytes, El
  Torito platform 0xEF, FAT image verified with `mdir`.
  **Stage 2 (tests 7-8) is NOT yet verified on this runner:**
  the VM was replaced mid-verification (2026-11-10 ~14:24),
  QEMU/the cross toolchain were wiped, and the pre-restart run
  passed tests 1-7 then died with a firmware Synchronous
  Exception (0x000000013C3A50CC) during test8 — open crash,
  see `docs/WINDOWS.md` Stage 2. The rebuilt ISO
  (17,438,720 bytes, with the Stage 2 tests) is on disk but
  unbooted until QEMU is back.
  **Stage 3 (tests 9-10) is wired into the UEFI test table but the
  ISO cannot even be rebuilt right now** — the cross toolchain is
  gone (`make uefi` fails). The on-disk ISO predates Stage 3.

## Build notes / pitfalls (for the next person)

- `ld --oformat pei-aarch64-little` hits a BFD assertion
  (`elfnn-aarch64.c:5027`) on ANY AArch64 input, even hello-world.
  Workaround: link a PIE/non-PIC ELF, then
  `objcopy -O pei-aarch64-little`. objcopy writes
  SectionAlignment/FileAlignment/SizeOfImage as 0 and ImageBase as 0
  — `scripts/patch_pe_subsystem.py` fixes all of them (Subsystem 10,
  ImageBase 0x100000000, SectionAlignment 0x1000, FileAlignment
  0x200, SizeOfImage/SizeOfHeaders computed from the section table).
- The PE has no `.reloc` section, but the image contains absolute
  pointers baked into `.rodata`/`.data` (pointer tables such as
  `tests[]` and `uefi_plat`, string-pointer tables in the decoder).
  Fix: link the ELF **at** the load address (`-Ttext=0x1004000f0`,
  i.e. ImageBase 0x100000000 + RVA), so every baked-in pointer is
  already correct at runtime. Do not link it at 0x400000.
- Bare-metal and UEFI builds need `-mgeneral-regs-only`: the
  compiler vectorises zeroing into NEON (`str q0`), and FP/SIMD is
  disabled at reset, so the first SIMD instruction traps with no
  vector table → silent hang.
- `make check-encodings` depends on `tests/check_encodings.c`,
  `src/arm64_emit.c`, `src/fx86.h` — touch the `.c` to force a
  re-run. `make baremetal`/`make uefi` do not depend on the
  Makefile — force a rebuild with `make -B <target>` after editing
  it, or touch a source file.
- `fx86` exit code = guest exit code (e.g. test1 run returns 55).
- A PE file must be read into a host-side buffer, not guest RAM:
  `fx_pe_load` zeroes the guest image area before copying sections
  out of the file, so a file sitting in guest RAM erases its own
  source (this bit test6 once: "cannot decode x86 at 0x11000").
- GAS rejects `or $0x80000001, %rax` (the immediate does not fit a
  signed 32-bit immediate as written); do large-OR immediates
  through a register (`mov $0x80000001, %rbx; or %rbx, %rax`).
- The VM can be replaced mid-session (service restart): system
  packages (QEMU, the aarch64 cross toolchain, AAVMF firmware)
  do NOT survive, only `~` does. If `qemu-system-aarch64` is
  missing after a restart, the toolchain needs reinstalling
  before any QEMU verification can run again.
