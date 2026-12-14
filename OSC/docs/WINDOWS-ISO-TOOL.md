# FisixOS Windows ISO Tool

Modify a Debian or Ubuntu Server installer ISO on a Windows PC so the
setup offers installing the FisixOS bootloader instead of GRUB. The
normal installer entry is never touched; a new, clearly labelled entry
is added to the boot menu:

- `Install Debian with FisixOS bootloader (instead of GRUB)`
- `Install Ubuntu with FisixOS bootloader (instead of GRUB)`

in both the isolinux (BIOS) and `grub.cfg` (UEFI) menus where present.
The input ISO is never modified in place; a new ISO is written
(default `<name>-fisix.iso`), its structure, boot entries and volume
label are verified, and SHA-256 sums of input and output are printed.

## Prerequisites (Windows)

- Python 3.8+ from python.org or the Microsoft Store (`py` launcher or
  `python` on PATH). No WSL, no pip packages: the tool is standard
  library only.
- An ISO repacking tool, one of:
  - **xorriso** (preferred). On Windows: install MSYS2, run
    `pacman -S xorriso`, and either run the tool from the MSYS2 shell
    or add `C:\msys64\usr\bin` to PATH. Replay mode preserves the
    El Torito BIOS + UEFI boot images, isohybrid GPT/MBR, Rock Ridge,
    Joliet and the volume label exactly; only the FisixOS payload and
    the two menu files change.
  - **oscdimg** from the Windows ADK (Deployment Tools). This path
    extracts and rebuilds the image; Rock Ridge symlinks/permissions
    are lost (Joliet names are kept), so xorriso is strongly
    preferred for real Debian/Ubuntu images.
  - 7-Zip alone can extract but cannot write a bootable ISO; it is
    used only as an extractor for the oscdimg path.
- The FisixOS multiboot bootloader binary. Build it with
  `make multiboot-bootloader` in `OSC/` (produces
  `EFI/BOOT/MULTIBOOT.EFI`, found automatically from the repo layout),
  or pass `--bootloader <path>`. The binary is never bundled in the
  repo and never downloaded by the tool.
- A Debian amd64 installer ISO (netinst or full) or an Ubuntu Server
  amd64 ISO. Ubuntu Desktop ISOs are detected and refused: Desktop
  support is not verified, because its installer does not offer the
  same autoinstall late-commands contract as Ubuntu Server. arm64
  images are refused; the bootloader is x86-64 UEFI (`BOOTX64.EFI`).

The tool never downloads executables. If no repacking tool is found it
prints install instructions and stops.

## Usage

From plain `cmd.exe` or PowerShell, in `OSC\tools\fisix-iso\`:

```bat
fisix-iso.bat modify debian-13.1.0-amd64-netinst.iso
fisix-iso.bat modify ubuntu-24.04.3-live-server-amd64.iso -o ubuntu-fisix.iso --first-boot
fisix-iso.bat inspect some-image.iso
```

```powershell
.\fisix-iso.ps1 modify debian-13.1.0-amd64-netinst.iso
```

Dragging an `.iso` file onto `fisix-iso.bat` runs `modify` on it.

Options:

- `-o, --output <file>`: output ISO (default `<name>-fisix.iso`).
- `--bootloader <file>`: FisixOS multiboot `BOOTX64.EFI` /
  `MULTIBOOT.EFI` (default: search `payload\`, the tool folder, the
  current folder, then `OSC\EFI\BOOT\MULTIBOOT.EFI`;
  `FISIX_BOOTLOADER` environment variable also works).
- `--first-boot`: after install, put FisixOS first in the UEFI
  BootOrder, preserving existing entries. Without it, BootOrder is
  left alone (the `FisixOS` Boot#### entry is still created when
  `efibootmgr` is available).
- `--keep-grub` (default, Ubuntu): keep GRUB's ESP entry as a fallback.
- `--replace-grub` (Ubuntu): after the FisixOS bootloader is installed
  and verified, remove GRUB's ESP files (`shimx64.efi`, `grubx64.efi`,
  `mmx64.efi`) and its UEFI entry. GRUB packages stay installed.
- `--force`: overwrite the output ISO if it exists.

`inspect` only reports detection (distro, version, flavour, arch,
volume label, BIOS/UEFI boot entries, supported or not) and changes
nothing.

## What the modified setup option does

Payload injected under `/fisix/` in the ISO: `BOOTX64.EFI` (the
specialized multiboot bootloader; its microkernel and servers are
compiled into that one binary, there are no separate server files),
`fisix-install-bootloader.sh`, `fisix-iso.json` (manifest), and the
distro seed below. Extra files placed in `payload\` next to the tool
ride along verbatim.

### Debian: GRUB is truly skipped

The new menu entry adds `preseed/file=/cdrom/fisix/preseed.cfg`. The
preseed file contains only:

```
d-i grub-installer/skip boolean true
d-i lilo-installer/skip boolean true
d-i preseed/late_command string ... fisix-install-bootloader.sh ...
```

(verified against the Debian Installation Guide preseed appendix).
No bootloader is installed by debian-installer at all, and every
other installer question is still asked normally. The late command
installs the FisixOS bootloader into the target.

### Ubuntu Server: GRUB is installed, then displaced

The new menu entry adds `ds=nocloud;s=/cdrom/fisix/nocloud/`, pointing
Subiquity at a NoCloud seed (`user-data` + `meta-data`) inside the
ISO. The seed sets `interactive-sections: ['*']` (documented in the
Subiquity autoinstall reference: ask every usual question, the file
only changes defaults/adds commands) plus `late-commands` that run the
FisixOS install script. The `autoinstall` kernel keyword is
deliberately omitted so Subiquity still asks for confirmation before
using the seed.

Honesty about GRUB: Subiquity/curtin has no documented autoinstall key
to skip GRUB installation, so on Ubuntu GRUB **is** installed by the
installer and then displaced by the FisixOS bootloader. This tool
never claims GRUB was skipped on Ubuntu. By default GRUB's entry is
kept as a fallback (`--keep-grub`); `--replace-grub` removes its ESP
entry/files after FisixOS is verified in place.

### The install script (both distros)

`fisix-install-bootloader.sh` runs in the installer environment with
the target mounted (and can be re-run later on the installed system;
it is idempotent and logs to `/var/log/fisix-bootloader.log`):

1. Finds or mounts the EFI System Partition.
2. Installs `\EFI\FisixOS\BOOTX64.EFI`.
3. Copies the newest installed kernel + initrd to the ESP as
   `\EFI\Debian\vmlinuz.efi` + `initrd.img` (or `\EFI\Ubuntu\...`) so
   the FisixOS bootloader boots Linux directly via EFISTUB, ignoring
   GRUB, and writes the Boot Loader Specification entry
   `\loader\entries\fisix-<distro>.conf` (title, version, linux,
   initrd, options) that the bootloader reads. The kernel command
   line is taken verbatim from an existing `grub.cfg` when present
   (Ubuntu), otherwise built as `root=UUID=... ro` from
   `/etc/fstab` (Debian, where GRUB never ran). `root=` is never
   invented.
4. Installs the kernel-upgrade hook (below).
5. Creates a UEFI Boot#### entry `FisixOS` via `efibootmgr` when
   available (no duplicate on re-run). BootOrder changes only with
   `--first-boot`, preserving existing entries.

### Kernel upgrades

`/etc/kernel/postinst.d/zz-fisix-bootloader` runs after every kernel
package install (the `zz-` prefix makes it run after initramfs-tools
has generated the new initrd) and refreshes the ESP kernel, initrd and
BLS entry, so the direct-boot entry always points at the current
kernel. Without it, the ESP copy would go stale on the first kernel
update.

## Secure Boot limit

The FisixOS bootloader is **unsigned** and will not load under Secure
Boot, not even via shim. The tool warns about this before repacking
and the install script warns again if it detects Secure Boot enabled;
neither silently breaks a Secure Boot install (the normal GRUB entry
and, by default, GRUB's installed entry remain usable). To boot
FisixOS: disable Secure Boot in firmware setup, or enroll a Machine
Owner Key (`mokutil --import`) and sign `\EFI\FisixOS\BOOTX64.EFI`
with `sbsign` using that key.

## Undo

- Reinstall GRUB: boot the distro (GRUB fallback entry, or the
  installer ISO in rescue mode), then `grub-install` +
  `update-grub` (Debian: `apt install grub-efi-amd64` first, since it
  was skipped).
- Remove FisixOS: delete `\EFI\FisixOS\` from the ESP, the
  `\loader\entries\fisix-*.conf` entry, the `FisixOS` Boot#### entry
  (`efibootmgr --bootnum XXXX --delete-bootnum`), and
  `/etc/kernel/postinst.d/zz-fisix-bootloader`. The
  `\EFI\Debian\` / `\EFI\Ubuntu\` kernel copies can be deleted too.
  Restore BootOrder with `efibootmgr --bootorder ...` if
  `--first-boot` was used.

## Tests and honest limits

`python3 test_fisix_iso.py` (60 checks): distro detection on
synthetic Debian/Ubuntu Server/Desktop/arm64/unknown layouts,
preseed/autoinstall generation with exact keys, grub.cfg and
isolinux menu injection (original entry byte-identical, idempotent),
install-script static checks and dry-runs against a fake target root
+ fake ESP (kernel/initrd copied, BLS entry written, hook installed,
second run identical, `--replace-grub` removes only GRUB ESP files),
xorriso command construction, and — when xorriso is present — full
modify + verify on synthetic bootable Debian-like and Ubuntu-like
mini ISOs (BIOS + UEFI El Torito entries and volume label preserved,
input untouched, in-place modification refused).

Not yet proven: a full Debian or Ubuntu install from a modified real
ISO, Windows/MSYS2/oscdimg runs (developed and tested on Linux; the
`.bat`/`.ps1` launchers are untested on real Windows), and booting
the installed system on real firmware. Those need Asher's test with a
real ISO in a VM or on hardware. The main FisixOS build is untouched
by this tool.
