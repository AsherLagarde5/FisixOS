# Rebound OS — the mobile edition of FisixOS

Rebound OS is **not a separate project**. It is FisixOS built with
the mobile configuration: phones and tablets, touch-first, ARM
first. One repo, one kernel tree, one build script — the mobile
build is just a compilation flag: `--mobile`.

```
./build.sh --mobile            # Rebound OS, ARM64 (default for --mobile)
./build.sh --mobile --x86      # Rebound OS on x86_64 (QEMU / PC test path)
./build.sh --mobile --pi       # Raspberry Pi target (ARM64, see below)
./build.sh                     # plain FisixOS, x86_64 (no --mobile)
```

## Target order

Asher's priority: **ARM first, then RISC-V, then x86**.

| Target | Flag | Status (2026-11-30, this VM) |
|---|---|---|
| ARM64 | `--arm` / `--pi` | **Works.** `arm64/kernel_arm.bin` rebuilt clean with `aarch64-linux-gnu-gcc` 13.3.0; QEMU virt boot test **16/16 checks pass** (`make -C arm64 test`). Serial shell only — no LVGL GUI on ARM yet, the GUI is x86-only for now. The ARM shell has a `launcher` command that lists the launcher pages and the blocker (see Launcher below). |
| RISC-V 64 | `--riscv` | **Stub.** No RISC-V port exists in this repo and no `riscv64-linux-gnu-gcc` toolchain is installed on this VM. `build.sh --riscv` exits 1 and says so. |
| x86_64 | `--x86` | **Works.** Full kernel + EFI loader + ISO; QEMU ISO boot reaches the boot menu (`EFI_MAIN_START`, `BOOT_MENU` seen in the serial log). |

`--pi` selects the ARM64 build as the Raspberry Pi test path.
There is **no Pi-specific kernel yet** (no BCM2712 UART/GPIO/
display driver), so `--pi` is tested on QEMU virt, not on a
real Raspberry Pi.

## Flags

All flags are accepted by `./build.sh` (run `./build.sh --help`).
Architecture is resolved by priority (ARM > RISC-V > x86),
not by argument order. `--mobile` defaults to ARM unless
`--riscv` or `--x86` is given.

| Flag | What it really does |
|---|---|
| `--mobile` | Rebound OS branding + mobile config: `FISIX_MOBILE` define (kernel prints a Rebound banner, EFI boot menu says "Rebound OS Bootloader"), ISO volume label `REBOUND`, touch-first LVGL GUI (touch input already exists in the kernel). ARM target by default. |
| `--arm` | Target ARM64 (`arm64/` port). Needs `aarch64-linux-gnu-gcc`. |
| `--pi` | Implies `--arm`; Raspberry Pi as the intended board (see status above). |
| `--riscv` | **Stub** — exits 1 with an explanation (see above). |
| `--x86` | Target x86_64 (the main kernel + EFI loader). |
| `--terminal-only` | Real: the kernel skips the LVGL shell entirely (`FISIX_TERMINAL_ONLY` in `kernel/kernel.c`) and stays on the batch/serial terminal. The EFI batch terminal still works. |
| `--legacy` | Real: old-hardware mode in `boot/efi_main.c` — RAM floor 128 MB → 64 MB, disk floor 1 GB → 512 MB, and a slow framebuffer is a warning, not a boot failure. |
| `--no-linux-support` | Real, runtime disable: the `deb` terminal command refuses, the XCalc GUI bridge is off, embedded `.deb`s are never installed (`deb_install_embedded` returns immediately), and the ring-3 ELF loader refuses every binary. **Honest limit:** the deb/ring3 code is still compiled in, because ring-3's ELF loader shares it — a full compile-out is a future step. |
| `--no-dos-support` | Real, compile-out: `caramel.c` (Caramel DOS emulation) is not compiled or linked. It has no callers outside itself, so this is clean. |
| `--no-internet-driver` | Real, compile-out + guards: `e1000.c` and `net.c` are not compiled, and `kernel.c` skips `e1000_init_kernel()`, `net_init()` and `net_poll()`. |
| `--no-github-check` | Guarantee, not a code path: this build performs no GitHub or network check at all (no `git ls-remote` / `curl` anywhere in the build). The flag just says so out loud. |
| `--iso` | Also builds `FisixOS.iso` (UEFI-bootable). |
| `--death` | The `make death` code is Asher's verbatim code in the Makefile ("You have been terminatered." + the MWAHAHA loop). It is **never executed** by a build — running it loops forever writing files. `--death` only verifies the code is still present. |
| `--run` | Boots the result in QEMU after building. x86: headless ISO boot, checks the serial log for `EFI_MAIN_START`. ARM: `make -C arm64 test` (the 16-check QEMU boot test). Never a real-hardware boot. |
| `--ignore-errors` | `make -k`: keep going past non-fatal build errors. A failed step still fails the build without it. |
| `--debug` | Debug build: `-O0 -g -DFISIX_DEBUG=1`. |

## Android 13 apps

Rebound can **inspect** Android 13 (API 33) APKs — package,
SDK levels, permissions, activities, native ABIs, Play
Services detection — and judge whether an app is a candidate
for the compatibility layer. See
[docs/ANDROID13.md](ANDROID13.md). **Two simple pure-Java
apps now actually run**: the mini-ART (`kernel/drivers/dex.c`)
executes a test app's `MainActivity.onCreate` and returns its
TextView text — ReboundHello ("Hello from Rebound OS") and
PlayEmuHello ("Hello from PlayEmu"), verified in a real QEMU
ISO boot on 2026-11-30 (serial lines `[FisixOS] DEX SELFTEST:
com.asher.reboundhello -> TextView='Hello from Rebound OS'`
and the PlayEmuHello line). **PlayEmu** (`kernel/drivers/
playemu.c`) is the clean-room fake Google Play Services: it
lies to apps that Play Services is present (GMS 24.22.12),
while honestly declining real sign-in, location, push,
attestation, and billing. No ART, no full framework, no
Binder yet — most apps still do not run; the doc has the
honest per-category table and the blocker list. Test apps:
`tools/rebound-hello/` and `tools/playemu-hello/` (both
targetSdk 33, built with the Android SDK on this VM). Host
tests: `tools/apk_host_test.c` 113 checks, `tools/
playemu_host_test.c` 57 checks, `tools/dex_host_test.c` 25
checks — 0 failures each. QEMU boot check:
`tools/dex-boot-check.py` (drives the first-boot flow and
greps the serial log for the DEX self-test).

## Launcher (Microsoft Launcher-like home screen, 2026-11-30)

`--mobile` on x86 uses the **Rebound launcher** as its home screen
instead of the GNOME-style desktop shell (plain FisixOS without
`--mobile` still uses the GNOME shell). The launcher is written
from scratch in LVGL in `kernel/drivers/lvgl_rebound.c` — it is
Launcher-*like* in behaviour and layout only. No Microsoft code,
assets, logos or branding are used.

Three pages in a swipeable tileview, starting on Home:

- **Home:** search pill on top (tap it to open the drawer with
  the keyboard up), a clock/date widget (real CMOS RTC), a
  weather card, 8 favourite apps, and a dock along the bottom
  (Terminal, Files, Browsy, Settings, Power).
- **Feed ("Glance", swipe right from Home):** calendar card
  (real date from the RTC), tasks (each one opens the app it
  names: Pong, Nano, Browsy), recent apps (the last three apps
  actually opened, in memory), and a news card.
- **App drawer (swipe left from Home):** every app, A–Z, with a
  search box and an on-screen keyboard that filters the list
  live as you type (case-insensitive substring). All 22 apps
  are reachable: Terminal, Files, NTFS, Nano, Calc, Games,
  Pong, Mines, Snake, Browsy, ReTerm, Z, Pathify, Settings,
  Power, Clipong, XCalc, Notepad, Clock, MS-DOS, Paint, All Apps.

How to open it: `./build.sh --mobile --x86 --iso`, boot the ISO,
log in, type `gui` at the batch terminal — the launcher draws
(`GUI_START LVGL Rebound launcher drawn` in the serial log).

Wired vs stubbed (honest):
- **Wired:** every app press opens the app through the existing
  FisixOS path and records it in the feed's Recent list; feed
  tasks open their app; drawer search filters live; clock/date
  read the real RTC. Closing an app window returns to the
  launcher (the app back-navigation in `lvgl_apps.c` /
  `deb_gui.c` calls the rebound shell under `--mobile`).
- **Stubbed:** weather has no data source (FisixOS has no
  weather service; the card says so); calendar has no event
  backend, so it only shows today's date; news has no feed and
  says it needs internet. No wallpaper picker, no icon packs,
  no user-addable/movable widgets yet — the feed cards are fixed.
  The on-screen keyboard is built from plain LVGL buttons: the
  vendored LVGL tree ships the keyboard widget's headers but
  not its `.c`, so `LV_USE_KEYBOARD` stays 0.
- **ARM:** the launcher does **not** draw on ARM. The ARM64
  port has no framebuffer/display driver and no LVGL port, so
  there is nothing for the launcher to draw into. The ARM shell
  has a `launcher` command that lists the pages and the blocker
  (verified live in QEMU). The launcher work needed for ARM is:
  a virtio-gpu (or other) framebuffer driver for QEMU virt,
  then porting `lvgl_port.c` + the LVGL memory/allocator setup
  to AArch64.

## Build-flag stamp (gotcha, read this)

`make` does **not** track flag changes: switching flags without
cleaning reuses objects built with the old flags. That bit us
during development — a `-O0 -g` EFI loader was reused by a later
build and OVMF refused to load it (`Load Error`, dropped to the
UEFI shell). `build.sh` now keeps a `.build-flags` stamp file and
runs `make clean` automatically whenever the flag set changes.
Do not delete `.build-flags` unless you want a full rebuild.

## What was verified (2026-11-30)

- `./build.sh --x86` — kernel + EFI loader build, pass.
- `./build.sh --mobile --x86 --terminal-only --legacy --no-linux-support --no-dos-support --no-internet-driver --debug --no-github-check --death --iso` — clean rebuild, pass; `caramel.o`, `e1000.o`, `net.o` absent; kernel 4,967,872 bytes; ISO label `REBOUND`.
- `./build.sh --mobile --arm` — clean ARM64 rebuild, pass (`kernel_arm.bin` 21,168 bytes, AArch64 ELF, entry `0x40080000`).
- `./build.sh --mobile --arm --run` — QEMU virt boot test, **16/16 pass**.
- `./build.sh --mobile --x86 --iso --run` — clean rebuild + QEMU ISO boot, `EFI_MAIN_START` + `BOOT_MENU` seen, pass.
- `./build.sh --riscv` — exits 1, honest stub message.
- `./build.sh --bogus` — exits 2, unknown flag.
- `./build.sh --help` — exits 0.
- **Launcher (2026-11-30):** host render test
  `tools/lvgl_rebound_host_test.c` — RED-PIXEL PASS, Home/Feed/
  Drawer all present, click Pong favourite opens PONG, feed
  task opens PONG, feed Recent lists Pong after opening it,
  drawer search "pong" leaves only Clipong + Pong visible.
  `./build.sh --mobile --x86 --iso` — pass; QEMU ISO boot draws
  the real launcher home screen (real RTC clock 20:06, 30 Nov
  2026 in the screenshot). `./build.sh --mobile --arm --run` —
  16/16 checks pass; the ARM `launcher` command was run live in
  QEMU and prints the pages + blocker. Plain `./build.sh --x86
  --iso` after the launcher work — pass (GNOME shell restored).

## What was NOT tested

- No real phone or tablet boot. Rebound OS has never run on
  real ARM phone/tablet hardware — QEMU virt only, serial shell.
- No Raspberry Pi boot (no Pi-specific kernel yet).
- No RISC-V build at all (no toolchain, no port).
- The `--terminal-only` kernel was build-verified only; it was
  not booted in QEMU to watch the GUI stay off.
- The `--legacy` thresholds were build-verified only; no
  sub-128 MB machine was booted.
- The `--no-linux-support` refusal paths were build-verified
  only; no QEMU boot was run with that exact flag set to watch
  the `deb` command refuse.
- Launcher: the on-screen keyboard was verified in the host
  render test only (typing via the textarea API) — no one has
  tapped its keys on a real touch screen or in QEMU yet, and
  the feed/drawer swipe gestures have only been exercised via
  the host test's tile switching, not by a touch swipe in QEMU.
  The launcher has never drawn on ARM (no framebuffer/LVGL
  port there yet).

## Files

- `build.sh` — the entry point (all flags).
- `kernel/drivers/apk.c`, `apk.h` — Android APK inspector
  (Android 13, API 33). See docs/ANDROID13.md.
- `kernel/drivers/playemu.c`, `playemu.h` — PlayEmu, the
  clean-room fake Google Play Services (presence lie +
  honest stubs; never talks to Google). New verdict
  `APK_VERDICT_PLAYEMU_COVERED`.
- `kernel/drivers/dex.c`, `dex.h` — mini-ART: minimal Dalvik
  interpreter (DEX 035, small opcode subset) + Activity /
  TextView / Bundle stubs. Runs a test app's `onCreate` at
  boot (`dex_selftest`) and from the `apk run` terminal
  command.
- `kernel/drivers/apk_embedded.c`, `apk_embedded.h` —
  generated by `tools/embed_apk.py`; bakes ReboundHello +
  PlayEmuHello into the kernel for the boot self-test.
- `tools/apk_inspect.py` — host-side APK inspector (Python).
- `tools/apk_host_test.c` — host test for the APK inspector.
- `tools/playemu_host_test.c` — host test for PlayEmu.
- `tools/dex_host_test.c` — host test for the mini-ART.
- `tools/dex-boot-check.py` — QEMU ISO boot check: drives
  first-time setup + login and greps the serial log for
  `DEX SELFTEST`.
- `tools/rebound-hello/` — Android 13 test app + build script.
- `tools/playemu-hello/` — GMS-only test app + build script.
- `Makefile` — `EXTRA_CFLAGS`, `ISO_LABEL`, and the
  `FISIX_NO_DOS_SUPPORT` / `FISIX_NO_INTERNET_DRIVER`
  source exclusions.
- `kernel/kernel.c` — `FISIX_MOBILE` banner, `FISIX_TERMINAL_ONLY`
  shell skip, `FISIX_NO_INTERNET_DRIVER` call guards.
- `kernel/drivers/gui.c` — `deb` command refusal.
- `kernel/drivers/lvgl_rebound.c` / `lvgl_rebound.h` — the Rebound
  launcher (Home / Glance feed / app drawer, `--mobile` shell).
- `kernel/drivers/lvgl_win8.c` — the GNOME-style desktop shell
  (plain FisixOS, without `--mobile`).
- `kernel/drivers/lvgl_apps.c`, `deb_gui.c` — app back-navigation
  returns to the rebound launcher under `--mobile`, GNOME shell
  otherwise.
- `tools/lvgl_rebound_host_test.c` — host render + click/search
  checks for the launcher.
- `arm64/shell_arm.c` — `launcher` command (ARM stub listing).
- `kernel/drivers/lvgl_apps.c` — XCalc bridge off.
- `kernel/drivers/ring3.c` — ELF loader refusal + self-test skip.
- `kernel/drivers/deb.c` — embedded `.deb` install refusal.
- `boot/efi_main.c` — `--legacy` thresholds, Rebound boot title.
- `docs/REBOUND-OS.md` — this file.
