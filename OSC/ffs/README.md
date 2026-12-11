# FFS — Fisix File System

A new, clean, documented, read/write filesystem for FisixOS. It is
**not** a rename of EOSFS (`kernel/drivers/eosfs.c`, which is mostly a
GPT listing plus a hardcoded fallback table) and **not** FisixFF
(`tools/make_ff.py`, magic `FFS1`, a frozen read-only archive).

- **Spec:** `../docs/FFS.md` — the on-disk format, written so someone
  else can implement a driver from the spec alone. Superblock,
  128-byte inodes (8 direct + single + double indirect, ~1 GiB max
  file), 64-byte directory entries, one free-space bitmap. **No
  journal in v1** (deliberate — see the spec for why, and the fixed
  write order that replaces it).
- **Reference core:** `../kernel/drivers/ffs_core.c` (+ `ffs_core.h`) —
  freestanding C, shared by every driver below so they cannot drift
  apart. `../kernel/drivers/ffs.c` / `ffs.h` is the FisixOS kernel
  wrapper (image-in-memory, like `fat.c`/`fisixff.c` in this tree).
- **Formatter + tools:** `../tools/mkfs.ffs.c` (`mkfs.ffs [-l LABEL]
  [-s SIZE_MB] <image>`, `--check`, `--uuid`),
  `../tools/ffs_tool.py` (pure-Python `info`/`ls`/`cat`, an independent
  re-implementation for cross-checking), `tests/populate_ffs.c`
  (write host files into an image).
- **Linux:** `linux/ffs_fuse.c` — FUSE driver (libfuse3). Builds, and
  its operations are proven by `--selftest` (see `tests/proof.log`).
  A real kernel mount was **blocked in this VM only**: no `/dev/fuse`
  (module not present, `mknod` denied, `modprobe fuse` fails) — see
  "What was proven" below.
- **BSD:** `bsd/ffs_fuse_bsd.c` — FreeBSD FUSE driver; includes the
  Linux driver file so the two cannot drift. Builds on Linux as a
  sanity check and its `--selftest` passes; not run on BSD (no BSD
  machine in this run).
- **Windows:** `windows/ffs_winfsp.c` — WinFsp user-mode driver
  (chosen over a kernel driver: no WDK, no kernel debugging, no
  code-signing certificate needed). Source written and reviewed; **not
  built or tested** — no Windows machine in this run.
- **GRUB:** `grub/ffs.c` + built `grub/ffs.mod` — read-only module.
  Proven by `grub-fstest` listing and reading files from a real FFS
  image (see `tests/proof.log`). Not yet boot-tested in QEMU/hardware.
- **rEFInd:** `refind/fsw_ffs.c` (+ headers, `ffs.inf`) — read-only
  FSW driver, modelled on `fsw_ext2.c`. **Built**: `refind/ffs_x64.efi`
  (PE32+ EFI driver) via the GNU-EFI route. Not yet boot-tested.

## Build everything (host)

```
# host test suite (same core the kernel uses)
gcc -O2 -Wall -Wextra -I../kernel/drivers -o /tmp/ffs_host_test \
    tests/ffs_host_test.c ../kernel/drivers/ffs_core.c
/tmp/ffs_host_test

# formatter
gcc -O2 -Wall -Wextra -I../kernel/drivers -o /tmp/mkfs.ffs \
    ../tools/mkfs.ffs.c ../kernel/drivers/ffs_core.c
/tmp/mkfs.ffs -l FFSTEST -s 16 /tmp/ffs-test.img
/tmp/mkfs.ffs --check /tmp/ffs-test.img

# Linux FUSE driver (+ self-test, no /dev/fuse needed)
gcc -O2 -Wall -Wextra -D_FILE_OFFSET_BITS=64 -I../kernel/drivers \
    linux/ffs_fuse.c ../kernel/drivers/ffs_core.c \
    -o /tmp/ffs_fuse $(pkg-config --cflags --libs fuse3) -lpthread
/tmp/ffs_fuse --selftest /tmp/ffs-test.img
# real mount (needs /dev/fuse on the host):
#   mkdir -p /mnt/ffs && /tmp/ffs_fuse /tmp/ffs-test.img /mnt/ffs

# kernel driver objects, exact kernel CFLAGS, both LVGL modes
# (full `make kernel` in this tree currently fails on the unrelated,
# untracked kernel/drivers/xz/ driver added by other work — see below)
```

## What was proven (2026-11-10, this run)

Full log: `tests/proof.log`.

1. Host test suite: all checks pass — format geometry matches the
   spec's test vectors exactly (1 MiB: 256 blocks, bitmap 1, inodes 64,
   inode table 2, data_start 4), mkdir/nested dirs, 200 KiB file
   round-trip (indirect blocks), overwrite, truncate shrink/extend,
   delete, non-empty-dir refusal, rename, remount persistence,
   corrupted superblock (bad magic, bad CRC) rejected.
2. `mkfs.ffs` formats and `--check` verifies (bitmap consistent, CRC OK).
3. Linux FUSE driver builds; `--selftest` passes (mkdir/create/write/
   read/getattr/truncate/unlink/rmdir through the FUSE op functions,
   persisted to disk).
4. GRUB `ffs.mod` builds; `grub-fstest` lists `/` and `/boot/grub/`
   and cats `/hello.txt` and `/boot/grub/grub.cfg` from a real FFS image.
5. rEFInd `ffs_x64.efi` builds (gnu-efi route).
6. Kernel driver files compile cleanly with the exact kernel CFLAGS
   in both `FISIX_USE_LVGL=1` and `FISIX_USE_LVGL=0` modes.

## What was NOT proven / does not work yet

- **Real FUSE mount on Linux**: blocked by this VM — no `/dev/fuse`,
  `mknod` denied, `modprobe fuse` fails (module absent from the VM
  kernel). The driver is ready; run it on any normal Linux host.
- **Full `make kernel`**: fails in this working tree on
  `kernel/drivers/xz/xz_crc32.c` — an untracked, pre-existing driver
  from other in-progress (.deb) work, unrelated to FFS. The FFS files
  themselves compile cleanly (see proof 6). Do not blame FFS for the
  xz breakage; whoever owns the xz driver needs to fix
  `xz_config.h` first.
- **Windows driver**: unbuilt/unmounted (no Windows here).
- **BSD driver**: unbuilt on BSD (no BSD here); builds on Linux.
- **GRUB/rEFInd real boot**: no QEMU in this VM; both are proven one
  step short of a boot (grub-fstest read, EFI driver link).
- **No journal, no `ffsck`, no symlinks/hard links, no rename of
  directories, 48-byte names, ~1 GiB max file** — all v1 limits, in
  the spec. A `block-device` kernel backend (EFI_BLOCK_IO instead of
  a whole-image buffer) is also still to do; the kernel driver works
  on an image buffer today.
- The GRUB/rEFInd build trees used for proof live outside the repo at
  `~/workspace/ffs-build/` (GRUB master + rEFInd sources, ~300 MB);
  the repo keeps only the FFS sources and the built `ffs.mod` /
  `ffs_x64.efi` artifacts.
