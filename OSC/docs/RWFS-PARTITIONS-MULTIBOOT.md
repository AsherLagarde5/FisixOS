# Read/write filesystem + partitioning + multi-boot

Stage done 2026-11-10. FAT32 write, GPT/MBR partitioning, and
multi-OS boot selection. No real-hardware boot is claimed
anywhere here: everything below is proven by host tests on
disk-image files, plus the kernel/loader builds. QEMU/OVMF are
not installed on this VM, so no VM boot was run in this stage.

## 1. Read/write filesystem: FAT32 write (chosen over EOSFS)

**Choice:** FAT32 write, not EOSFS write. EOSFS in this tree is
a listing stub (hardcoded entries, no on-disk format, no
allocator), so "writing EOSFS" would mean inventing a
filesystem from scratch. FAT32 is the real on-disk format of
every FisixOS EFI System Partition - the installer formats
FAT32, UEFI firmware, Windows and Linux all read it - so a
FAT32 writer gives real persistence and real
interoperability. A brand-new FisixOS filesystem (FFS) is a
separate, later stage: it needs its own on-disk format plus
Linux/Windows/BSD and GRUB/rEFInd drivers. EOSFS was left
exactly as it is; it was NOT renamed to FFS.

**What was built** (`kernel/drivers/fat.c`, `fat.h`):

- `fat_write_file()` - create or overwrite (truncate), any
  size, multi-cluster. Allocates clusters first-fit, links
  them in **both** FAT copies, writes the data, then swaps the
  directory entry. A failed write leaves the old file
  untouched. Zero-length files use no clusters.
- `fat_delete_file()` - frees the chain in both FATs, marks
  the entry 0xE5, and also marks any LFN entries immediately
  before it.
- `fat_mkdir()` - creates a directory with `.` / `..`, returns
  success if it already exists.
- `fat_list_dir()` / `fat_list_root()` - root and
  subdirectories. `fat_read_file()` now takes paths
  (`EFI/BOOT/BOOTX64.EFI`, `DATA/INNER.TXT`), not just root
  8.3 names.
- `fat_free_bytes()` - free/total data bytes; FSInfo
  free-count + next-free hint updated on every alloc/free.
- `fat_format_fat32()` - format a blank buffer as FAT32
  (BPB, FSInfo, backup boot sector, both FATs, empty root).
- `fat_probe()` - 1 = FAT volume, reports FAT16 vs FAT32.

**Rules / limits:** 8.3 names only (longer components are
truncated, e.g. `MICROSOFT` -> `MICROSOF`; LFN entries are
skipped on read and cleared on delete, never created).
FAT16 volumes stay **read-only**: writes return
`FAT_ERR_NOT_FAT32` (the ESPs FisixOS makes are FAT32).
Oversize writes, bad names and a full directory are refused
with an error code, never a partial write. Existing files a
write does not touch are left byte-identical.

**How persistence works:** the writer operates in place on a
mutable volume image buffer. The caller owns flushing that
buffer to disk: the host test writes it to a file; in
FisixOS the block layer (`block.h`) moves the same bytes
to/from a disk. Nothing here uses a RAM-only pool.

**Wiring to the rest of the OS:**

- `kernel/drivers/vfs.h` / `vfs.c` - mount a FAT32 volume
  image (`vfs_mount`); `proc.c` now delegates every `.fse`
  file operation (read/write/delete/mkdir/exists/size/
  dir_list, plus copy-then-delete rename for files <= 64 KiB)
  to the mounted volume. **Honest limit:** nothing in the
  kernel mounts a volume yet, because no kernel block driver
  is wired to a volume (see below), so `proc` file_write
  still returns -1 at runtime until a volume is mounted.
  Mounting it is one `vfs_mount()` call once a block driver
  can hand the kernel a volume image; no further `proc.c`
  change is needed.
- `deb_persist()` (`kernel/drivers/deb.c`, `deb.h`) - writes
  an installed package's staged files onto a FAT32 volume
  image (tar paths mapped to 8.3, directories created as
  needed, e.g. `./usr/bin/hello` -> `USR/BIN/HELLO`). This is
  the step that makes a `.deb` install permanent instead of
  RAM-pool-only. The staging pool is left untouched, so
  `deb remove` still works afterwards.
- `nvme_write_lba()` (`kernel/drivers/nvme.c`) - NVMe Write
  opcode 0x01, a mirror of the existing read path, plus
  `nvme_block_dev()` exposing namespace 1 as a
  `fisix_block_dev_t`. **UNPROVEN on hardware or in QEMU in
  this stage** - do not call it on a disk with data you care
  about until a VM test has written and re-read a scratch
  disk. That VM test is the next step for the kernel block
  path; there is no AHCI/SATA write driver at all yet.

## 2. Partitioning: GPT + MBR

**What was built** (`kernel/drivers/part.c`, `part.h`,
`kernel/drivers/block.h`, `block.c`):

- One block-device interface (`fisix_block_dev_t`: sector
  read/write/flush + byte helpers with read-modify-write,
  RAM-disk backend) shared by the host test, the bootloader
  and the kernel, so the same partition code runs everywhere.
- GPT: parse (primary header, **falls back to the backup
  header** when the primary CRC is bad), create a fresh GPT,
  add (auto-placed, 1 MiB aligned, largest free gap),
  delete, resize (grow only into free space, shrink always),
  set the legacy-BIOS-bootable attribute. Every edit rewrites
  **both** the primary and the backup header + entries, with
  fresh CRC32s. 128 entries, 512-byte sectors only (same
  limit as the installer). Unique GUIDs are deterministic
  (xorshift seeded from disk size + index) so host and
  loader behaviour match; a real RNG source would be better
  on hardware.
- MBR: parse, create a fresh MBR, add/delete/resize primary
  partitions (max 4), set the 0x80 boot flag on one.
- Known type GUIDs: EFI System, Microsoft basic data, Linux
  filesystem, Linux swap, FisixOS data (custom GUID).
- OS detection (`part_os_detect_on_volume`): classifies a FAT
  volume by its bootloader files - `BOOTMGFW.EFI` ->
  Windows, `UBUNTU`/`DEBIAN`/`FEDORA` shim/grub or
  `BOOT/GRUBX64.EFI` -> Linux, `BOOTX64.EFI` + `KERNEL.BIN`
  -> FisixOS. It does not mount NTFS/ext4, so a Windows/Linux
  install is detected from its ESP, not its data partition.

**Limits, stated plainly:** `part_resize` only moves the
partition's last LBA - it does **not** resize the filesystem
inside, and shrinking can destroy filesystem data past the
new end (shrink the filesystem first). No LVM, RAID, dynamic
disks, or encrypted volumes. No filesystem creation from the
partitioning code itself (FAT32 formatting is `fat_format_fat32`,
used by the host test; the installer's own formatter is
unchanged).

**Loader terminal command** (`boot/efi_main.c`, `part`):

```
part list [disk]                                   read-only
part os                                            OSes found, by bootloader file
part mklabel <disk> gpt|mbr CONFIRM               wipes the disk
part create <disk> esp|fisix|windows|linux|swap <sizeMB> [name]
part delete <disk> <idx> CONFIRM
part resize <disk> <idx> <newSizeMB>              (filesystem inside NOT resized)
part boot <disk> <idx>                            set boot flag, clear others
```

Writes refuse the disk FisixOS booted from, and
`mklabel`/`delete` need a literal `CONFIRM`. The command
runs before ExitBootServices, using UEFI Block I/O through
the same `fisix_block_dev_t` the host test uses.

## 3. Multi-OS / multi-boot

What already existed: the bootloader menu scans every
SimpleFileSystem for `*.EFI` files and chainloads any of them
with `LoadImage`/`StartImage` (`boot_chainload`). What this
stage added:

- **OS labels in the boot menu.** Non-FisixOS EFI files are
  no longer bare `Boot <path>` lines; they are labelled from
  their path: `Windows Boot Manager`, `Linux (Ubuntu)`,
  `Linux (Debian)`, `Linux (Fedora)`, `Linux (GRUB)`, or
  `Other EFI`, with the path and disk still shown. A disk with
  Windows, Linux and FisixOS side by side now reads as three
  operating systems.
- **`part os`** (above): lists every detected OS on every disk.
- **Saved boot choice (`BOOT.CFG`).** `\FISIXOS\BOOT.CFG` on
  the boot ESP, two keys: `default=N` (menu number to boot,
  0 = first Installed, as if Enter was pressed) and
  `timeout=S` (seconds to wait for a key before booting the
  default, 0 = wait forever). Loader terminal commands:
  `boot show`, `boot set-default <n>`, `boot timeout <secs>`.
  The parser/formatter (`kernel/drivers/bootcfg.c`) is pure
  string logic and host-tested. FisixOS never rewrites the
  firmware BootOrder - this only picks among the entries its
  own menu already shows.
- **Chainloading is the boot mechanism, and it is the honest
  limit of this stage.** FisixOS boots another OS by asking
  UEFI to load that OS's own bootloader (`bootmgfw.efi`,
  `shimx64.efi`, `grubx64.efi`). It does not boot a Windows or
  Linux kernel itself, does not parse BCD or GRUB config, and
  does not chainload legacy MBR boot sectors. If the other
  OS's own bootloader is intact, picking it in the menu boots
  it; if that bootloader is broken, FisixOS cannot fix it.

## Proof

Run from `OSC/`:

```
bash tools/run_rwfs_part_tests.sh
```

| Test | Checks | Result |
|---|---|---|
| `tools/rwfs_host_test.c` (FAT32 write, vfs, deb persist, reload) | 57 | 0 failures |
| `tools/part_host_test.c` (GPT/MBR, resize, OS detect, bootcfg, block) | 67 | 0 failures |
| `tools/verify_multiboot_disk.py` (independent GPT/MBR/FAT parse) | 53 | 0 failures |
| `tools/verify_rwfs_img.py` (independent FAT32 parse) | 18 | 0 failures |
| **Total** | **195** | **0 failures** |

Artifacts (regenerated by the run):

- `tools/rwfs_test.img` - 128 MiB FAT32 volume with the
  written files still in it after a save/reload cycle.
- `tools/multiboot_test.img` - 256 MiB GPT disk: FisixOS ESP
  64M, Shared Data 64M (holding a Windows bootloader
  stand-in), Ubuntu 80M (resized from 64M), each holding a
  FAT volume with its OS's bootloader files.
- `tools/mbr_test.img` - 64 MiB MBR disk, one 20 MiB FAT32
  primary left after the delete/resize sequence.
- Logs: `tools/rwfs_host_test.log`,
  `tools/part_host_test.log`,
  `tools/verify_multiboot_disk.log`,
  `tools/verify_rwfs_img.log`.

The two Python verifiers use only the stdlib and none of the
FisixOS C code: they re-parse GPT headers/entries CRCs
(primary + backup), check for overlaps and alignment, walk
FAT chains (no shared/looping clusters, both FAT copies
identical, FSInfo free count matches a FAT scan), and compare
file contents byte for byte.

Builds (this stage, no real-hardware boot claimed):

```
make kernel FISIX_USE_LVGL=1   # passes
make kernel FISIX_USE_LVGL=0   # passes
make FISIX_USE_LVGL=1          # loader passes (BOOTX64.EFI + INSTAL.BIN)
make FISIX_USE_LVGL=0          # loader passes
```

## What still does not work, and why

- **No volume is mounted in the kernel at runtime.** `proc`
  file_write and `deb_persist` are host-proven, but the
  kernel has no block driver wired to a volume image yet.
  Next step: a VM test that writes through `nvme_write_lba`
  to a scratch disk and re-reads it, then a `vfs_mount` of
  the NVMe namespace's ESP in `kernel.c`. No AHCI/SATA write
  driver exists yet at all.
- **NVMe write is unproven.** See above; do not use it on a
  real disk yet.
- **No LFN creation.** 8.3 names only; long names are
  truncated. Reading LFN files works only through their 8.3
  alias. LFN creation is the next filesystem step.
- **FAT16 is read-only.** Writes refuse with
  `FAT_ERR_NOT_FAT32`.
- **Partition resize does not resize filesystems.**
- **No GRUB/BCD parsing, no MBR-sector chainloading, no
  booting another OS's kernel directly.** Chainloading the
  other OS's own EFI bootloader is the mechanism.
- **No VM boot was run in this stage** (no QEMU/OVMF on this
  VM). The bootloader `part`/`boot` commands and the menu
  changes compile into the loader and the strings are
  present in `BOOTX64.EFI`, but they have not been exercised
  interactively.
- **FFS (new FisixOS filesystem) is not built here.** It
  needs its own format plus Linux/Windows/BSD and GRUB/rEFInd
  drivers; that is a separate stage. EOSFS was left alone.

## Files

- `kernel/drivers/fat.h`, `fat.c` - FAT16/32 read + FAT32 write/format
- `kernel/drivers/vfs.h`, `vfs.c` - mounted-volume layer, proc wiring in `proc.c`
- `kernel/drivers/block.h`, `block.c` - block-device abstraction + RAM disk
- `kernel/drivers/part.h`, `part.c` - GPT/MBR + OS detection
- `kernel/drivers/bootcfg.h`, `bootcfg.c` - BOOT.CFG parse/format
- `kernel/drivers/deb.h`, `deb.c` - `deb_persist()` (+ `DEB_ERR_DISK`)
- `kernel/drivers/nvme.h`, `nvme.c` - `nvme_write_lba()`, `nvme_block_dev()` (unproven)
- `boot/efi_main.c` - `part` + `boot` commands, OS-labelled menu, BOOT.CFG auto-boot
- `Makefile` - new objects in both loader builds
- `tools/rwfs_host_test.c`, `tools/part_host_test.c`,
  `tools/verify_multiboot_disk.py`, `tools/verify_rwfs_img.py`,
  `tools/run_rwfs_part_tests.sh`
- `docs/RWFS-PARTITIONS-MULTIBOOT.md` - this file

All new code in this stage is original FisixOS code (GPLv2,
like the repo). No third-party code was added here; the
well-known GPT type GUIDs are UEFI-spec constants, not code.
