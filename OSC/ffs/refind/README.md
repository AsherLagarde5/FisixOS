# rEFInd driver for FFS (read-only)

Files:

- `fsw_ffs.c` / `fsw_ffs.h` / `fsw_ffs_disk.h` — the FSW driver, modelled
  on `fsw_ext2.c` / `fsw_ext2.h` / `fsw_ext2_disk.h` in the rEFInd source
  tree (`filesystems/`). Implements the FSW dispatch table: volume
  mount/free/stat, dnode fill/free/stat, block mapping (`get_extent`,
  direct + single + double indirect, holes read as sparse), directory
  lookup and directory read. FFS v1 has no symlinks, so `readlink`
  reports not-found.
- `ffs.inf` — EDK2 module description, modelled on `ext2.inf`. Note the
  `FILE_GUID` is the FFS GPT partition type GUID, not a random GUID;
  keep it in sync with `docs/FFS.md`.

## Build (EDK2 / TianoCore, x64)

From a checkout of rEFInd (https://sourceforge.net/projects/refind/),
copy these files into its `filesystems/` directory, add `ffs` to the
`FILESYSTEMS` list in `filesystems/Makefile`, then:

```
cd filesystems
make ffs            # TianoCore EDK2 build, produces ffs_x64.efi
```

Or with GNU-EFI (no EDK2 needed):

```
cd filesystems
make ffs_gnuefi     # produces ffs_x64.efi via Make.gnuefi
```

Install by copying `ffs_x64.efi` to the rEFInd drivers directory
(usually `/boot/efi/EFI/refind/drivers_x64/`); rEFInd loads it at boot
and can then read FFS volumes.

## Status

- Source written and reviewed against the FSW pattern in the rEFInd
  tree cloned for this stage (SourceForge, 2026-11-10).
- **Built and proven to link**: `ffs_x64.efi` (57,344 bytes, PE32+
  EFI boot-service driver) was built here with the GNU-EFI route
  (`make DRIVERNAME=ffs -f Make.gnuefi` in rEFInd's `filesystems/`
  directory, gnu-efi 3.0.15), alongside a control build of the stock
  `ext2_x64.efi` driver from the same tree. The built driver is kept
  in this directory as `ffs_x64.efi`. The EDK2/TianoCore route
  (`ffs.inf`, `make ffs`) was not attempted.
- **Not yet boot-tested**: the driver must still be loaded by a real
  rEFInd on UEFI hardware (or in a VM with an FFS volume) and used to
  read a file before it is claimed working end to end. No QEMU was
  available in this run. What *is* proven is the on-disk format itself
  (host tests + GRUB module reading the same images), so a boot-time
  failure would be a driver-integration issue, not a format issue.
