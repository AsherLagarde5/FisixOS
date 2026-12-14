# FisixOS Bootloader

Two builds, one classifier, one microkernel, one image installer.

- `make bootloader` — only the normal FisixOS bootloader
  (`EFI/BOOT/BOOTX64.EFI`): Installed/Live/Installer/RAM modes,
  classified multiboot entries, microkernel terminal, terminal
  fallback.
- `make multiboot-bootloader` — specialized standalone
  bootloader (`EFI/BOOT/MULTIBOOT.EFI`) for Linux + Windows
  machines: EFI auto-detection, labeled choice menu, Windows
  Boot Manager chainload, Linux direct EFISTUB/UKI boot ignoring
  GRUB, terminal fallback, microkernel stage with BOOTNEXT.JSON
  reboot auto-boot, FisixOS as one entry among them. Usable
  without installing full FisixOS.
- `make install-image` — prebuilt `FISIXOS/INSTALL.IMG` +
  `FISIXOS/PARTITION.IMG` with `.sha256` sidecars.
- `make host-tests` — classifier, microkernel, BOOTNEXT and
  installer host tests.

Secure Boot limit, stated plainly: FisixOS bootloader binaries
are unsigned and will not load with Secure Boot on. Shim
signing is out of scope. The installer warns about this before
offering to set FisixOS first to boot.

## Two stages: UEFI shim, then its own microkernel

Stage A is a thin UEFI shim: scan/classify entries, collect the
GOP framebuffer, ACPI RSDP, memory map and runtime-services
pointer, honor a valid `\FISIXOS\BOOTNEXT.JSON` (below), show
the menu, chainload external EFI programs with
LoadImage/StartImage, or hand off to the FisixOS kernel.

Stage B is the bootloader's own microkernel, entered only from
the explicit "Microkernel terminal" menu entry or the
`microkernel` terminal command. Stage A calls ExitBootServices;
after that point no UEFI boot-services calls happen anywhere
(runtime services only: variables, reset, time). The default
boot path is unchanged until host + QEMU tests prove more.

Microkernel core (`boot/microkernel.c`) contains only:

- priority + round-robin scheduler (step-function model in v1;
  no full preemptive context switch yet — honest limit),
- IPC endpoints/queues with capability-style handles
  (slot + generation; bad, stale, wrong-holder and
  wrong-rights handles are rejected),
- frame allocator over the UEFI memory map (only
  ConventionalMemory is handed out; reserved/ACPI/MMIO never),
- task create/exit/crash/restart.

Everything else is a server task talking over IPC
(`boot/mk_servers.c`):

- console server: GOP framebuffer text + serial mirror,
- input server: PS/2 set-1 keyboard + COM1 serial (no xHCI or
  I2C HID yet, so laptops without PS/2 use serial in v1),
- storage server: NVMe + GPT ESP scan + FAT read/write
  (no AHCI driver in tree; ESP staged in RAM scratch,
  512/256/64 MiB fallback; only changed sectors written),
- menu/terminal task: `help`, `list`, `boot N`, `diag`,
  `reboot`, `shutdown`, using console/input/storage IPC only.

A crashed server is reported and restarted by the supervisor;
if that fails, a minimal serial panic terminal (`r` reboot,
`s` shutdown) takes over instead of a silent hang. Failure
before ExitBootServices returns to the UEFI menu.

The main FisixOS kernel is not rewritten into a microkernel in
this phase. Later, these servers could host FisixOS services;
that is future work, not claimed here.

## BOOTNEXT.JSON: reboot, delete, then auto-boot

Windows bootmgfw, Linux UKI/EFISTUB, Haiku, LiberNT and
OpenCore all expect UEFI boot services and cannot be
chainloaded after ExitBootServices. So when the microkernel
menu/terminal user picks an external OS, the storage server
writes `\FISIXOS\BOOTNEXT.JSON` on the boot ESP (FAT write,
flush, read-back verify; write failure stays in the terminal
with an error, never reboots into nothing), then warm-resets
via runtime ResetSystem.

Schema v1, strict, 4 KiB cap, bounded parser (unknown
keys/versions/actions, duplicates and trailing garbage are
rejected):

```json
{"version":1,"action":"chainload","label":"Windows Boot Manager","vendor":"Microsoft","esp_guid":"","volume_label":"","loader":"\\EFI\\Microsoft\\Boot\\bootmgfw.efi","cmdline":"","initrd":[]}
```

Linux-direct example:

```json
{"version":1,"action":"linux-direct","label":"Ubuntu (direct)","vendor":"ubuntu","esp_guid":"","volume_label":"","loader":"\\EFI\\Linux\\ubuntu.efi","cmdline":"root=UUID=... ro quiet","initrd":["\\initrd.img"]}
```

On the next boot, Stage A checks for BOOTNEXT.JSON before the
menu: read it, parse and validate it, **delete the file and
verify the deletion, and only then auto-boot** what it named
(rescan to match path/filesystem; Linux-direct reproduces
kernel + initrd + cmdline exactly). Delete-before-boot is
mandatory, so a failing entry can never reboot-loop:
chainload failure returns to the normal menu with the file
already gone. If deletion fails, nothing auto-boots; the menu
shows an error. Invalid/oversized JSON is deleted, menu shows
an error, nothing is guessed. Entry no longer found: file
already deleted, menu with error. FisixOS itself boots by
direct handoff without the reboot or JSON. The cost for
external OSes from the microkernel is one extra reboot;
direct Linux bzImage-protocol loading from the microkernel is
a documented future step, not claimed in v1.

## EFI auto-detection

Every SimpleFileSystem is walked; entries are classified by
the pure classifier in `boot/bootdetect.c` (host-tested with
synthetic ESP trees). Detection is labeling + chainload choice
only: no other OS's files, BCD, config.plist or grub.cfg are
modified, and firmware BootOrder is never rewritten here.
Entries are deduplicated, the running bootloader is excluded,
OS entries sort before firmware/diagnostics, and the menu
timeout/default come from `\FISIXOS\BOOT.CFG`. Any key
interrupts the countdown. Chainload failure returns to the
menu/terminal with the error instead of dying.

### Vendor-folder naming

The first component under `\EFI\<Vendor>\` is parsed
case-insensitively (UEFI Forum ESP registry plus well-known
unregistered folders). Precedence: specific file/config
evidence beats the vendor-folder map, which beats the generic
folder-name label, which beats unknown. Original path
capitalization is kept for display and chainloading.

| ESP evidence | Label | Chainload target |
|---|---|---|
| `\EFI\Microsoft\Boot\bootmgfw.efi` | Windows Boot Manager | bootmgfw.efi |
| `\EFI\ubuntu\shimx64.efi` (+ grub/mm companions) | Ubuntu (one entry) | direct kernel if reachable, else shim (labeled fallback) |
| `\EFI\debian\`, `fedora\`, `arch\`, `Manjaro\`, `Pop_OS*\`, etc. | distro by folder | direct kernel/UKI if reachable, else shim/GRUB fallback |
| `\EFI\Linux\*.efi` | Linux UKI by filename/title | the UKI directly |
| `\EFI\systemd\systemd-bootx64.efi` | systemd-boot | systemd-boot |
| `\EFI\refind\refind_x64.efi` | rEFInd | rEFInd |
| `\EFI\Apple\...` | Apple/macOS firmware | that .efi |
| `\EFI\HAIKU\BOOTX64.EFI` or `haiku_loader.efi` | Haiku | haiku_loader |
| `\EFI\BOOT\android.cfg` / grub.cfg androidboot | Android-x86 (or derivative name from config) | direct kernel if reachable, else its GRUB (labeled fallback) |
| `\EFI\LiberNT\Boot\winload.efi` (+ boot manager) | LiberNT (one entry, never Windows) | its boot manager preferred |
| `\EFI\OC\OpenCore.efi` + `config.plist` | macOS (OpenCore) | OpenCore.efi |
| `\System\Library\CoreServices\boot.efi` | macOS | boot.efi |
| `\EFI\FoobarOS\loader.efi` (unknown vendor) | FoobarOS (folder name + path) | loader.efi |
| `\EFI\Dell\...`, `HP\`, `Lenovo\`, `ASUS\`, `MSI\`, AMI/Insyde/Phoenix, Intel Firmware, AMD, etc. | `<Vendor> firmware/diagnostics` | only when explicitly picked; never default |

OEM/firmware folders are not OSes. Dell is BIOS
recovery/diagnostics, not a Dell OS: a `\EFI\Dell\Bios\Recovery\*.rcv`
folder with no .efi produces no boot entry at all (it may
appear in terminal diagnostics as a detected vendor folder).
OpenCore `Drivers\*.efi` and `Tools\*.efi` are never listed,
and the same-ESP `\EFI\BOOT\BOOTX64.EFI` OpenCore bootstrap is
deduped into the macOS (OpenCore) entry. A bare
`\EFI\BOOT\BOOTX64.EFI` with no other evidence stays unknown
unless a bounded content-signature check (capped prefix scan
for Haiku/OpenCore/GRUB/Android signatures, host-tested
against false positives) identifies it.

### Linux: direct boot, ignore GRUB

If a Linux distro has an EFI file that leads directly into the
OS, GRUB is not executed:

1. Unified Kernel Images first: `\EFI\Linux\*.efi` (BLS Type
   #2) chainloaded directly, labeled `<Distro> (direct)`.
2. EFISTUB kernels on a SimpleFileSystem (`vmlinuz*.efi`,
   Pop_OS-style `\EFI\Pop_OS-<uuid>\vmlinuz.efi` + initrd,
   Arch-style `\vmlinuz-linux` + `\initramfs-linux.img`):
   LoadImage the kernel itself, command line via LoadOptions
   including `initrd=\absolute\esp\path` (backslashes) per
   initrd/microcode image. `root=` and friends are never
   invented.
3. Kernel/initrd/cmdline evidence, in order: BLS Type #1
   `\loader\entries\*.conf` + `\loader\loader.conf` default;
   systemd-boot entries; grub.cfg/android.cfg parsed only as a
   source of linux/initrd/cmdline lines to reproduce directly
   — reading GRUB's config to bypass GRUB is the point.
   Options are preserved verbatim; multiple kernels stay
   individually selectable, default first where config says so.

Honest fallback, labeled `<Distro> (via GRUB/shim)`, only when
no direct path is reachable: kernel/initrd on ext4/btrfs
`/boot` UEFI cannot read (typical Ubuntu/Debian/Fedora GRUB
installs), no CONFIG_EFI_STUB, cmdline undeterminable, or
Secure Boot requires the signed shim chain. Then shimx64.efi
(Secure Boot) else grubx64.efi is chainloaded. The menu shows
the direct entry as the distro's entry; terminal `bootlist`
shows the GRUB fallback path. Android-x86 follows the same
rule.

## Terminal fallback

If kernel/GUI load fails, a boot entry fails, or the user
picks `0) Terminal` / presses a key during the countdown, the
bootloader drops into a working text terminal (plain UEFI
console, no GUI dependency) instead of hanging or
reboot-looping. Commands: `help`, `bootlist`/`list` (label,
vendor folder, full path, Linux direct vs GRUB fallback),
`rescan`, `bootentry <n>`, `diag` (memory map summary, GOP
mode, filesystems, Secure Boot, vendor folders), `microkernel`,
`install`, `part`, `boot`, `ntfs`, `gui` (retry kernel),
`reboot`, `shutdown` (real ResetSystem). The microkernel
terminal task offers the same list/boot/diag/reboot/shutdown
shape over IPC.

## Image installer

The installer writes a prebuilt image; it never copies itself
or the running OS while running. Install media carries
`\FISIXOS\INSTALL.IMG` (whole-disk GPT image),
`\FISIXOS\PARTITION.IMG` (single-partition FAT32 image) and
`.SHA` sidecars (sha256sum format; `INSTALL.IMG.sha256` on the
build host). Payload inside both images is the installed-only
bootloader (no Installer entry), `kernel.bin`, `startup.nsh`
and original-source apps only (CliPong). No installer payload,
no BOOTNEXT.JSON. The chosen image is loaded fully into RAM
and its SHA-256 (and GPT, whole-disk) verified before any
target is touched; missing/corrupt image aborts with nothing
written and no fallback to copying the running installer.

Whole-disk mode: whole spare disk only, boot/install-media
disk excluded, `ERASE` + disk-number re-confirm, raw BlockIO
write with progress, flush, read-back hash verify, GPT backup
header/entries relocated for the real disk size. The ESP
partition is not grown; space past the image stays
unallocated, stated plainly rather than risking FAT
corruption to claim it.

Single-partition mode (dual-boot safe): only the chosen
partition's LBA range is written (`ERASE-PARTITION` +
re-confirm). Running-OS, install-media and ESP partitions are
refused. Afterwards FisixOS gets its own EFI file in the
existing ESP — `\EFI\FisixOS\BOOTX64.EFI` (payload bytes from
the verified image, never the running installer) plus
`\EFI\FisixOS\FISIXOS.JSON` recording the partition GUID:

```json
{"version":1,"partition_guid":"<canonical GUID>","kernel_path":"\\KERNEL.BIN"}
```

Every existing ESP file (Microsoft, BOOT, ...) is preserved;
free space is checked first. Optional, default No: create a
`Boot####` NVRAM entry and prepend it to BootOrder,
preserving existing entries, with read-back verification and
a separate BootNext one-time choice. BootOrder is never
touched without that explicit yes.

The same image installer is available inside FisixOS (GUI
terminal `install`, `install partition <n> ERASE-PARTITION`)
sharing the `boot/install_image.c` core; in-OS v1 is NVMe
only, refuses ESP/image partitions, does the ESP assignment,
and leaves BootOrder to the bootloader's opt-in. Whole-disk
from the running OS is refused (it would erase itself).

Limits: 512-byte sectors, FAT code area zero (images are not
legacy-BIOS bootable), no partition/FAT grow, ESP staging in
RAM (256 MiB cap in bootloader installer, 64 MiB in OS).
fat.c writes 8.3 names, so BOOTNEXT.JSON / FISIXOS.JSON may
land on disk as BOOTNEXT.JSO / FISIXOS.JSO; Stage A checks
both names.

## Honest unproven list

Host-tested: classifier (207 checks), microkernel + BOOTNEXT
(566 checks), installer core (108 C + 44 Python checks).
Builds pass for normal, bootloader-only and multiboot targets
and install images verify. QEMU/OVMF proven 2026-12-14:
synthetic ESP detection/labels (Windows, Linux direct,
macOS OpenCore, Haiku, Ubuntu GRUB fallback; Dell .rcv folder
produced no entry), chainload-failure return to menu,
terminal bootlist/diag, microkernel entry post-ExitBootServices
with PS/2 terminal, BOOTNEXT.JSON write+verify on NVMe ESP,
warm reset, Stage A delete-then-boot attempt, failure to menu
with file gone and no loop, whole-disk image install to a
blank disk (hash verified, GPT backup relocated), and
single-partition install preserving a fake Windows ESP while
assigning EFI/FISIXOS/BOOTX64.EFI + FISIXOS.JSO. Not yet
proven: chainloading real Windows/Linux/Haiku/Android-x86/
LiberNT/macOS, microkernel input/storage and NVRAM BootOrder
changes on real firmware/hardware, in-OS installer on real
NVMe. Those need a real multi-boot machine; OpenCore
detection is synthetic-ESP tested only.
