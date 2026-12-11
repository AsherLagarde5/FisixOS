# FisixOS ARM64 port — stage report (2026-11-10)

Target: Apple A10 Fusion, iPod touch (7th generation). Status:
**the kernel boots to a working serial shell in QEMU ARM64, and
does NOT boot on real A10 hardware yet.** Nothing in this
directory claims otherwise.

## What boots and runs now (proven in QEMU)

QEMU virt (`-machine virt -cpu cortex-a57 -m 512`), raw binary
loaded at `0x40080000`, no KVM:

- EL drop (EL2/EL3 -> EL1), VBAR_EL1 vector table, BSS zeroing,
  SP_EL1/SP_EL0 stacks, DTB pointer saved from x0.
- Exception vectors: synchronous (BRK/SVC decode + recovery),
  IRQ, FIQ, SError. `fault` and `svc` shell commands prove it.
- GICv2 distributor + CPU interface, real dispatch: timer PPI 30,
  UART IRQ 33, SGI 0 (boot self-test). IRQ counts are printed,
  not assumed.
- ARM generic timer (CNTP) at 100 Hz; uptime from CNTVCT_EL0;
  ticks increase under test.
- PL011 UART, interrupt-driven RX ring + polled TX; the shell
  reads it (echo, backspace, commands).
- Minimal FDT parser: discovers RAM (512 MB), UART base + IRQ,
  GIC bases, CPU count, virtio-mmio nodes (32, detection only)
  from the DTB QEMU hands over in x0.
- Serial shell: `help info dt a10 ticks mem echo delay fault svc
  clear reboot poweroff`. PSCI SYSTEM_OFF exits QEMU (returncode 0).
- Reuses FisixOS's own `fisix_printf` from `../kernel/lib`
  (compiled in, not copied). No code was copied from Asher's
  other Rust OS project or from LetsGo-OS in this stage; nothing
  needed copying — the ARM64 bring-up is small, original code
  written from the public ARM/GIC/PL011/FDT specs.
- Apple A10 layer (`a10.c`, `a10_uart.c`, `a10_aic.c`): SoC
  identification, S5L UART driver (register layout per Linux
  `samsung_tty` Apple support + PongoOS: ULCON 0x00, UCON 0x04,
  UFCON 0x08, UTRSTAT 0x10, UTXH 0x20, URXH 0x24), AIC
  interface. Bases come only from a real Apple device tree at
  runtime; until then they refuse to touch hardware. The `a10`
  shell command prints the target status.

## Proof

- Build: `cd arm64 && make clean && make` — clean, no warnings
  except the linker's RWX LOAD segment note (expected: a bare
  kernel with no separate RX/RW segments in this stage).
- Test: `make test` runs `test_qemu.py` (16 checks).
  Result on the final run: **16/16 passed**.
- Log: `qemu_arm64.log` (in this directory) — full serial log
  of the passing run: banner, FDT parse, GICv2 init, timer,
  SGI self-test (total_irqs 1 -> 13 over 300 ms), shell
  commands, BRK + SVC recovery, ticks 15 -> 252 increasing,
  PSCI poweroff.
- Binaries: `kernel_arm.bin` (20,584 bytes), `kernel_arm.elf`.

## Bugs found and fixed during this stage (kept here so nobody re-learns them)

1. QEMU `-kernel` with an ELF passes **x0 = 0**, not the DTB.
   The raw binary gets the DTB in x0 (0x48000000 for -m 512).
   Test with the `.bin`, not the `.elf`.
2. The raw `.bin` started with the `.note.gnu.build-id` section,
   so QEMU executed note bytes as code. Fixed with
   `--build-id=none` + `-fno-asynchronous-unwind-tables` + objcopy
   stripping; entry is now exactly 0x40080000.
3. `-serial mon:stdio` sends typed input to the QEMU monitor,
   not the guest. Use `-serial stdio -monitor none`.
4. QEMU virt `-kernel` enters at **EL1**, not EL2.
5. GIC: writing the active-clear to 0x300 hits ISACTIVER
   (set-active), not ICACTIVER (0x380) — it marked every
   interrupt active, so HPPIR/IAR stayed 1023 forever even
   though ISPENDR showed interrupts pending. Fixed to 0x380.
6. `wfi` in a delay loop sleeps through a pending-but-not-taken
   interrupt on this machine; delays spin on CNTVCT instead.
7. SVC's ELR already points *past* the SVC (it is a call);
   only BRK's ELR points at the faulting instruction. Advancing
   ELR for SVC skipped the caller's first instruction.

## What does NOT work, and why

- **Real iPod touch / A10 hardware: not booted, not attempted.**
  There is no A10 device here, no DFU/checkm8 run, no loader.
  The QEMU PL011/GICv2/FDT path cannot run on A10: A10 has no
  PL011 and no GIC. The kernel detects Apple MIDR (0x61) and
  stops with the A10 status instead of touching QEMU hardware
  addresses.
- **A10 boot chain (future work, needs real hardware):**
  DFU -> checkm8 exploit (unpatchable BootROM, A5-A11) ->
  PongoOS-style loader -> kernel image + Apple device tree in
  RAM. Then: Apple-DT parser (Apple DT is NOT Linux FDT),
  S5L UART base + AIC base from a real DT dump, AIC register
  programming against the Linux `irq-apple-aic` map.
- **No MMU** (all physical addresses), no SMP (1 CPU), no
  display (QEMU virt has no display without a virtio-gpu
  driver; A10 display needs the DCP driver), no storage
  (virtio-blk only detected; A10 NAND needs its own driver),
  no touchscreen / USB / Wi-Fi on either target, bump
  allocator only (no free-list), no GUI/LVGL on ARM64 yet,
  no .fse / .deb app loading on ARM64 yet (x86 .fse binaries
  are x86 code; ARM64 app loading is future work).
- The `a10_aic` driver is an interface + not-ready state, not
  a programmed interrupt controller: its register offsets are
  not guessed. Same discipline for the A10 UART base.

## Files

| File | What it is |
|---|---|
| `entry_arm.S` | EL drop, VBAR, BSS, stack, DTB save |
| `vectors_arm.S` | 16-entry VBAR table, save/restore |
| `exception.c/h` | sync/IRQ/FIQ/SError handlers |
| `gic.c/h` | GICv2 driver + SGI + diagnostics |
| `timer.c/h` | ARM generic timer, 100 Hz tick |
| `fdt.c/h` | minimal FDT parser + hardware record |
| `uart_pl011.c/h` | PL011 UART (QEMU virt only) |
| `cpu_arm.c/h` | MIDR / EL / Apple detection |
| `kprintf.c/h` | formatted output via fisix_printf |
| `mem_arm.c/h` | bump allocator |
| `shell_arm.c/h` | serial shell + PSCI |
| `a10.c/h` | A10 identification + boot-chain status |
| `a10_uart.c/h` | Apple S5L UART (base from Apple DT) |
| `a10_aic.c/h` | Apple AIC interface (not-ready stub) |
| `arm_kernel.c` | boot order + IRQ self-test |
| `kernel_arm.ld`, `Makefile` | link at 0x40080000, `make test` |
| `test_qemu.py` | QEMU boot test, 16 checks |
| `qemu_arm64.log` | passing-run serial log |

## Constraints honoured

- No M1 port. No changes to `gui.c`, to any x86 kernel file,
  to `../Makefile`, or to any folder with "cline" in it.
  No git reset/pull/push. No reimplementation of Z/Pathify/
  ReTerm. No profanity in any new file (checked with grep).
  No real-hardware boot claimed.
