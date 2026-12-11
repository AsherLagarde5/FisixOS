# Booting Windows under fx86 — honest staging plan

Goal: run x86_64 Windows (10 / 11) on ARM64 (Apple M-series, A16)
through the fx86 translator. Windows boots like this on x86_64:

```
UEFI firmware -> bootmgfw.efi (x86_64 PE) -> winload.efi (x86_64 PE)
  -> ntoskrnl.exe + HAL + drivers (ring 0, paging on, interrupts on)
  -> session manager, login, desktop
```

fx86 today is none of that yet: it runs flat x86_64 Linux-ABI
binaries in a 1 MiB flat RAM with no paging, no interrupts, no
devices, and only syscalls 0/1/60. Booting Windows is therefore
not one job — it is a stack of jobs, roughly in this order. Each
stage is only "done" when its test passes on all four fx86 runners
(host interpreter, qemu-aarch64 native, bare-metal, UEFI ISO).

## Stage 1 — Run a real x86_64 UEFI PE application [DONE 2026-11-10]

Why first: `bootmgfw.efi` and `winload.efi` are both x86_64 PE
files. If fx86 cannot load and run a PE, it cannot even start the
Windows boot chain. This stage proves the format, not Windows.

- PE32+ loader (`src/pe_loader.c`): DOS header, PE signature,
  COFF + optional header, section table, copy sections to guest
  RAM, apply base relocations (DIR64/HIGHLOW), entry point.
- Guest UEFI environment (`src/uefi_guest.c`): a guest-visible
  EFI System Table, ConOut (OutputString), BootServices
  (AllocatePages/FreePages/GetMemoryMap/AllocatePool/FreePool/
  ExitBootServices/Stall/CopyMem/SetMem/CalculateCrc32) and a
  RuntimeServices table, all backed by host implementations.
  The guest calls them through function pointers, like real UEFI
  code does — so CALL/JMP through memory (`call *8(%rcx)`) is now
  decoded and translated. The pointers point at tiny guest stubs
  (`mov $service-id, %rax; syscall; ret`); the existing SYSCALL
  path dispatches on the service id (0xE000 range) to the host.
- Test: `test6_pe` — a hand-built x86_64 UEFI PE (built by
  `scripts/make_test_pe.py` from a flat binary) that prints via
  ConOut, allocates a page, reads the memory map and exits boot
  services, then returns EFI_SUCCESS. Expected exit code 0.
  Any check failing exits 99 instead.

## Stage 2 — Guest paging / software MMU [PARTIALLY DONE 2026-11-10]

Windows turns paging on almost immediately (winload runs with
paging on; the kernel never runs flat). What is done:

- Guest page-table walker (`fx_translate_addr` in `src/core.c`):
  guest CR3 -> 4-level tables, VA -> PA on every guest memory
  access (translated code and interpreter alike), 64-entry
  direct-mapped TLB, 2 MiB / 1 GiB large pages translated (not
  TLB-cached). Unmapped or read-only-write faults set
  fault_addr/fault_code and halt with exit 0xFE (a real #PF
  delivery to a guest IDT is Stage 3's job).
- Privileged instructions, decoded + interpreted: MOV to/from
  CR0/CR2/CR3/CR4/CR8, LGDT/LIDT, WRMSR/RDMSR (EFER only, others
  logged + ignored), INVLPG, CLTS, SMSW/LMSW. MOV CR is also
  translated (block-ending host call); the rest fall back to the
  interpreter. A CR write flushes the TLB and the translation
  cache between blocks, so no stale VA->PA mapping survives.
- Translated blocks in paged mode call `fx_translate_host` for
  every memory access (loads, stores, MOVZX, PUSH/POP, CALL/RET
  stack access); caller-saved guest regs (R10/R11/R12/R13/R15)
  and NZCV are saved/restored around the helper call. Correct
  but slow; a TLB fast path is future work. Known limits:
  an access that crosses a page boundary is translated only
  for its first page; the UEFI services assume the guest calls
  them with paging off (bootloaders do), though their guest
  pointers now go through the translating accessors.
- Tests: `test7_paging` builds 4-level tables, enables paging
  (CR3 + CR0.PG|PE), and proves a non-identity map: VA 0x400000
  -> PA 0x20000, written via the VA, read back via the VA and via
  the identity-mapped PA, then the reverse; also reads CR3/CR0
  back. Exit 88. `test8_pagefault` touches unmapped VA 0x800000
  and must halt with exit 254 (#PF). Both pass on the host
  interpreter, qemu-aarch64 native (test7: 0 interpreted insns),
  and bare-metal.

What is NOT done in Stage 2:

- Guest RAM grows from 1 MiB to gigabytes (Windows will not even
  start winload in 1 MiB; plan for at least 2 GiB of guest RAM,
  allocated on demand by the host, not a flat array). Still 1 MiB.
- UEFI ISO boot re-verification for the Stage 2 tests is PENDING:
  the VM was replaced mid-verification (2026-11-10 ~14:24) and
  QEMU/the cross toolchain were wiped; the pre-restart UEFI run
  passed tests 1-7 then printed a firmware Synchronous Exception
  (0x000000013C3A50CC) during test8 — an open crash to
  investigate once QEMU is back, before Stage 2 can be called
  done on all four runners.

## Stage 3 — Interrupts, exceptions, timers [PARTIALLY DONE 2026-11-10]

What is done:

- IDT + exception delivery (`fx_deliver_exception` in `src/core.c`):
  reads the 16-byte interrupt/trap gate at IDTR + vector*16, pushes
  the same-privilege frame (RFLAGS, CS, RIP, plus the error code
  first when the fault pushes one) onto the guest stack, clears IF
  for interrupt gates, and jumps to the handler. RFLAGS is built
  from the ARM NZCV store + the IF bit (CF is approximate after
  SUB/CMP, where ARM C = NOT x86 CF); IRET restores NZCV + IF from
  the popped RFLAGS. No IDT, a not-present gate, or a fault while
  reading the gate/pushing the frame returns -1 and the caller halts.
- Page faults are now DELIVERED instead of halting: the walker and
  the memory accessors set `fault_pending` (with fault_addr and the
  #PF error code — bit 0 = P, now correct: 0 for not-present, 1 for
  a protection violation; bit 1 = W), and `fx_run` delivers vector
  14 with CR2 = the faulting address, or halts (0xFE) if no IDT is
  set up. The faulting instruction's RIP is preserved (the
  interpreter leaves rip at pc; translated paged accesses epilogue
  with the faulting pc, not pc_after), so the handler's IRET
  re-executes it. Stack ops (PUSH/POP/CALL/RET) undo their RSP
  change on a fault in the interpreter so the retry is clean; the
  translated path does not roll RSP back (known limit, see README).
  Host-mediated calls (Linux write syscall, UEFI services) still
  halt (0xFE) on a faulting guest pointer, since the syscall already
  consumed its return address.
- Local APIC timer (`fx_apic_tick`, MSR-programmed): IA32_APIC_BASE
  (0x1B), SVR (0x80F), LVT Timer (0x832: vector, mask, periodic),
  Timer Initial Count (0x838, arms it), Current Count (0x839,
  read-only), Divide Config (0x83E). It counts down once per
  `fx_run` iteration and raises a pending interrupt on expiry
  (reloads if periodic); `fx_run` delivers it at the next block
  boundary when IF is set. APIC MMIO (0xFEE00000) is NOT done.
- Instructions: STI/CLI, INT imm8, INT3, IRETQ — decoded, interpreted,
  and translated as block-ending host calls.
- Tests: `test9_timer` builds an IDT entry for vector 0x20, programs
  the APIC timer (100 iterations/tick, periodic), STIs, and spins;
  the handler counts ticks in memory. Exit 89 (needs >= 5 ticks;
  it saw ~6675 on the host). `test10_pf` leaves VA 0x400000 unmapped,
  installs a #PF handler, enables paging, and touches the VA; the
  handler maps PT2[0] = 0x20003 and IRETs, the store re-executes and
  succeeds, and CR2 is checked. Exit 90. Both pass on the host
  interpreter; all 10 tests pass there (`logs/host_run8.log`).

What is NOT done in Stage 3:

- ARM64 / bare-metal / UEFI verification: the VM replacement wiped
  the aarch64 cross toolchain and QEMU (`make arm` /
  `make baremetal` fail with `aarch64-linux-gnu-gcc: No such file
  or directory`), so the translated STI/CLI/INT/IRET host calls, the
  paged fault epilogues, and the two new tests have NOT run on ARM
  yet. They are wired into the bare-metal and UEFI test tables and
  the ISO build, ready to run when the toolchain is back.
- #UD delivery for undecodable instructions (still halts 0xFD),
  IOAPIC, HPET/ACPI timer, IPI delivery, and HLT waking on an
  interrupt.

## Stage 4 — Devices and disk [NOT DONE]

- Disk: read the Windows ISO / installed disk. Needs a block
  device model (virtio-blk or NVMe or AHCI/SATA), GPT parsing,
  and NTFS read (for the BCD store and `bootmgfw.efi` itself —
  the BCD lives on the EFI system partition, FAT32, which is
  easier; the Windows partition is NTFS).
- Display: a framebuffer the guest kernel can draw to (GOP in
  UEFI, then the Windows display driver — the generic framebuffer
  path only gets as far as the boot logo; real graphics needs a
  GPU model, which is out of scope for a first boot).
- Input: keyboard (PS/2 or USB HID) for the boot menu / recovery.
- Test: read `EFI/Microsoft/Boot/bootmgfw.efi` and the BCD off a
  real Windows ISO image through the emulated disk, under fx86.

## Stage 5 — winload + kernel [NOT DONE]

- Load the real `bootmgfw.efi` from a Windows 10/11 x64 ISO
  (Asher supplies the ISO — there is no Windows image on this VM),
  let it load `winload.efi`, then the kernel. This is where the
  missing pieces show up one by one: CPUID leaves Windows
  checks, SSE/AVX, MSRs, ACPI tables (the kernel reads ACPI for
  power, APIC, HPET — fx86 must serve plausible tables), HAL
  expectations, driver loading (disk driver first, then the rest).
- Success bar for this stage, stated plainly: the Windows boot
  logo appears and the kernel reaches session manager, not just
  "the bootloader started". Anything less is a stage-4 result.

## What this is NOT

- Not a shortcut through QEMU: fx86 is a from-scratch translator
  (see ATTRIBUTION.md). QEMU's TCG already boots Windows x86 on
  ARM hosts — that is the existence proof that this shape of
  project works, and the scale reference: it is years of work by
  many people. fx86 is one person plus Muse; expect stages, not
  a weekend.
- Not Windows on ARM: Windows 11 ARM64 runs natively on ARM
  hardware and needs no translator. The point here is x86_64
  Windows binaries (and the x86_64 FisixOS kernel) running on
  ARM through translation.
- Not a promise: until Stage 5's bar is met on a real machine,
  "boots Windows" is a goal, not a claim. Each stage's doc line
  above says DONE or NOT DONE; believe the NOT DONEs.
