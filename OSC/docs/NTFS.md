# NTFS read/write in FisixOS

NTFS is the filesystem Windows uses. FisixOS can read and write it:
list volumes, read files, create/overwrite/delete files, and make
directories. This is the stage that was built "just to piss
Microsoft off" — a clean-room FisixOS driver, not a port of
ntfs-3g.

> **Not booted on real hardware.** The host test below proves the
> driver against a real NTFS image on Linux. No QEMU/OVMF boot
> was run (none installed on this VM), and the kernel path has
> not run on the Latitude 5420 yet.

## What works

| Path | Read | Write | Notes |
|---|---|---|---|
| Host test (`tools/ntfs_host_test.c`) | yes | yes | Full proof, see below |
| Loader `ntfs` command (`boot/efi_main.c`) | yes | yes | UEFI Block I/O `ReadBlocks`/`WriteBlocks` |
| Kernel (`kernel/drivers/ntfs_kernel.c`) | yes | **no** | NVMe read-only until `nvme_write_lba` is proven |
| GUI NTFS tile/screen | yes (list) | no | List-only; no typing wired in LVGL screens |

Driver: `kernel/drivers/ntfs.c` (~2150 lines) + `ntfs.h`.
Freestanding C, no libc, no heap, all static state, one volume
mounted at a time. The caller supplies block read/write
callbacks; byte offsets are absolute within the NTFS volume
(the caller applies the partition offset).

- **Read:** resident and non-resident unnamed `$DATA`, sparse
  holes read as zeros, directories via `INDEX_ROOT` +
  `INDEX_ALLOCATION`/INDX blocks, nested paths, case-insensitive
  lookup, `..` via the parent reference in `$FILE_NAME`.
- **Write:** create, overwrite (grow/shrink, resident <->
  non-resident), delete files, `mkdir`. Allocation uses the
  real `$Bitmap` (write-through 1-cluster cache, shared by the
  volume bitmap and the `$MFT` `$BITMAP`); MFT records are
  allocated via the `$MFT` `$BITMAP`; directory entries are
  inserted in `$UpCase` sort order (ASCII fold); inserting into
  a small directory grows its `INDEX_ROOT` attribute.
- **API:** `ntfs_probe`, `ntfs_mount(ops, writable, info)`,
  `ntfs_unmount`, `ntfs_is_mounted`, `ntfs_error_name`,
  `ntfs_list`, `ntfs_stat`, `ntfs_read_file`,
  `ntfs_write_file`, `ntfs_delete`, `ntfs_mkdir`.

## Safety measures (so a Windows volume is not corrupted)

- **Boot-sector validation:** OEM `"NTFS    "`, `0x55AA`, sane
  bytes/sector, sectors/cluster, total sectors, MFT/MFTMirr
  LCNs, record size. The backup boot sector (last sector of
  the device) is checked too.
- **`$MFTMirr` check:** the first 4 MFT records are compared
  against the mirror, ignoring the USA fixup array and LSN
  (which legitimately differ). A mismatch refuses the mount.
- **Dirty volumes are refused for writing.** A read/write
  mount is refused if the `$Volume` dirty flag is set or if
  `hiberfil.sys` is present in the root (hibernated Windows).
  A dirty volume is never repaired — that is Windows'
  `chkdsk` job, not ours.
- **Dirty flag around mutations:** `$Volume` dirty is set
  before any mutation and cleared only after the whole
  operation completes. A crash mid-write leaves the volume
  dirty, so Windows runs `chkdsk` instead of trusting a
  half-written state. The mirror copy of MFT record 3 is kept
  in sync when the flag is set/cleared.
- **Write order:** data clusters -> bitmap -> MFT record ->
  directory entry. Delete order is the reverse (directory
  entry first, then free clusters), so a crash leaks clusters
  instead of leaving a dangling pointer.
- **Runlist validation:** every run is checked (LCN in range,
  no overlapping runs, VCN coverage exact) before it is used.
  All attribute/record offsets are bounds-checked.
- **Refused for writing:** compressed files, encrypted files,
  sparse files, and MFT records 0-15 (system files:
  `$MFT`, `$LogFile`, `$Volume`, …) can never be written or
  deleted.
- **No `$LogFile` journal replay** (see "Does not work"):
  that is exactly why dirty volumes are refused instead of
  repaired.
- **512-byte sectors only** in the loader and kernel paths;
  a 4Kn device is refused, not guessed at.

## What does NOT work (stated plainly)

- `$LogFile` journal replay — dirty volumes are refused,
  not repaired.
- Compressed files: neither read nor write.
- Encrypted files: neither read nor write.
- Alternate data streams: only the unnamed `$DATA` is used.
- Files with `$ATTRIBUTE_LIST` / extension MFT records.
- Hard links, quotas, reparse points.
- Cluster size > 16 KiB or MFT record size > 4 KiB.
- Directory insert when every index block is full
  (`NTFS_ERR_DIR_FULL` — no B-tree split yet).
- Non-ASCII sort order is approximate (ASCII fold only).
- Files created by FisixOS have no `$SECURITY_DESCRIPTOR`.
  Windows and ntfs-3g accept them (verified by the host
  test), but they carry no ACL.
- Root listings show NTFS metadata entries (`$MFT`,
  `$LogFile`, `$Extend`, …) — they are genuinely in the
  root index; ntfs-3g's `ntfsls` hides them.

## Using it

### Loader terminal (read + write)

```
ntfs                          list NTFS volumes found
ntfs ls <vol> [path]          list a directory (default /)
ntfs cat <vol> <path>         print a text file (first 64 KiB)
ntfs write <vol> <path> <text>  create/overwrite a text file
ntfs del <vol> <path>         delete a file or empty directory
ntfs mkdir <vol> <path>       create a directory
```

Volumes are numbered `[0]`, `[1]`, … in the order found.
Example: `ntfs ls 0`, `ntfs write 0 NOTES.TXT hello windows`.

### GUI (read-only list)

Start screen, **NTFS** tile (page 1): shows the first NTFS
volume found on the NVMe disk at boot, with its root listing.
That scan runs in `kernel_startup` after `nvme_init()` and
only reads. For read/write, use the loader `ntfs` command.

### Kernel path (read-only)

`kernel/drivers/ntfs_kernel.c`: scans the NVMe namespace for
GPT Microsoft Basic Data partitions (plus a whole-disk
superfloppy fallback), probes each with `ntfs_probe`, mounts
read-only, and keeps the root listing as text for the GUI
(`ntfs_kernel_text()`). The block ops have no write callback,
so a writable mount fails with `NTFS_ERR_READ_ONLY`. The NVMe
driver does have `nvme_write_lba`, but it is **unproven** on
hardware/QEMU (see `kernel/drivers/nvme.h`) — kernel NTFS
writes stay off until that write path is proven on a scratch
disk.

## Host test (the proof)

```
tools/run_ntfs_test.sh        # run from OSC/
```

- Test image: `tools/ntfs_test/test.img` (64 MiB, created by
  `mkntfs`, label `FISIXTEST`, 512-byte sectors, 4096-byte
  clusters, 1024-byte MFT records).
- Reference "Windows-created" files made with ntfs-3g
  `ntfscp`: `WINFILE.TXT` (77 bytes, resident) and
  `BIGFILE.BIN` (200000 bytes, non-resident). These are the
  files FisixOS must read correctly; ntfs-3g is the
  independent writer here, not code in the OS.
- Result (2026-11-10, re-run after the loader/GUI work):
  **65 checks, 0 failures, ALL PASS** — full mode 40, dirty
  mode 8, corrupt mode 2, read-only mode 15.
  Log: `tools/ntfs_test/ntfs_host_test.log`.
- Independent ntfs-3g verification in the same log:
  `ntfscat` sha256 of the FisixOS-written `WINFILE.TXT`
  (3000 bytes, seed 5) =
  `4f1309fea2d2d1051b7bf7d8fcf66ab4e23db489a7a43f5870330d9abaae4a10`;
  `FISIX-BIG.BIN` (200000 bytes, seed 99) =
  `07cb89b46b97b3c9acceaa2f0534a2d6ef8998be9e21fe041a3aed10f23f6872`;
  both match the expected patterns. `BIGFILE.BIN` is gone
  after FisixOS deletes it. `ntfsfix -n` reports no errors,
  Volume Flags `0x0000`, Volume State 91.
- Negative tests: a dirty volume refuses a read/write mount
  (8 checks), a corrupt boot sector refuses probe (2 checks).
- ntfs-3g checker binaries are stock Ubuntu ntfs-3g
  2022.10.3, extracted to `tools/ntfs_test/ntfs-3g-bin/`
  (host-side checker only, NOT part of FisixOS). No `/dev/fuse`
  on this VM, so verification is via `ntfscp`/`ntfsls`/
  `ntfscat`/`ntfsfix`/`ntfsinfo`, not a FUSE mount.

## Build proof

From `~/workspace/fisixos/OSC/` (2026-11-10, clean rebuilds):

- `FISIX_USE_LVGL=1 make kernel` — pass
  (`kernel.bin` 1,723,304 bytes)
- `FISIX_USE_LVGL=0 make kernel` — pass
  (`kernel.bin` 875,538 bytes)
- `FISIX_USE_LVGL=1 make` (loader) — pass
  (`EFI/BOOT/BOOTX64.EFI` 300,347 bytes)
- `FISIX_USE_LVGL=0 make` (loader) — pass

Note: `/tmp` on this VM is a 512 MB tmpfs and filled up
transiently during one build (a concurrent job), failing a
compile with "No space left on device". Retrying with
`TMPDIR` pointed at a workspace scratch directory passed;
the failure was the tmpfs, not the code.

## License / attribution

The driver is **clean-room FisixOS original code, GPLv2**
(same license as the repo). No ntfs-3g or libntfs code was
copied into the OS. ntfs-3g (GPLv2) was used only as an
independent host-side tool to create reference volumes and
verify FisixOS-written files. See
`LICENSES/THIRD-PARTY.md`. The on-disk format facts were
verified against a real `mkntfs` volume (see `ntfs.h`).
