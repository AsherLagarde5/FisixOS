# FFS — Fisix File System (version 1)

FFS is a small, simple, memorable on-disk filesystem for FisixOS, designed so
a competent programmer can implement a driver from this document alone. It is
**not** EOSFS (the earlier FisixOS experiment in `kernel/drivers/eosfs.c`,
which is mostly a GPT listing plus a hardcoded fallback table) and it is **not**
FisixFF (`tools/make_ff.py`, magic `FFS1`), which is a frozen read-only file
archive, not a filesystem. FFS is a real read/write filesystem with files,
directories, free-space management and persistence to disk.

License: GPLv2, like FisixOS. Reuse is welcome with attribution.

## Design goals (in priority order)

1. **Simple and memorable.** One block size, one inode size, one directory
   entry size, one free-space bitmap. No extents, no B-trees, no journal in v1.
2. **Easy to implement from scratch.** Every structure is a fixed-size,
   little-endian, naturally aligned record. No variable-length records except
   directory names, which are length-prefixed inside a fixed 64-byte slot.
3. **Safe enough to trust with real files.** Superblock CRC32, a clean flag,
   and a fixed write order (data blocks, then inode, then bitmap, then
   directory, then superblock) so a crash mid-write loses at most the file
   being written, never the directory structure.
4. **Adoptable outside FisixOS.** The same on-disk format is used by the
   FisixOS kernel driver, the Linux FUSE driver, the BSD FUSE driver, the
   Windows WinFsp driver, the GRUB module and the rEFInd driver.

## What v1 does NOT do (deliberate)

- **No journaling.** Chosen deliberately: a journal doubles the format's
  complexity and is the part most often implemented wrong. v1 relies on the
  write order above plus the clean flag. A journal is planned for v2 (see
  "Future work"). After an unclean shutdown, run `ffsck` (planned; v1 ships
  only a `--check` mode in `mkfs.ffs` that verifies the superblock CRC and
  bitmap consistency) or simply re-mount: the bitmap is the authority and an
  interrupted write can only leak blocks, never corrupt a directory.
- **No hard links, symlinks, or extended attributes.** `link_count` exists in
  the inode for future use; v1 drivers must treat it as 1 for files and
  directories.
- **No permissions enforcement.** Unix-style mode bits are stored, not
  enforced (FisixOS is single-user; the FUSE drivers map them to the host).
- **No compression, encryption, or deduplication.**
- **No sparse files in v1.** Writing a hole allocates zero blocks on disk in
  the core (unmapped logical blocks read as zeroes), but `ffs_truncate`
  extending a file does not pre-allocate; drivers must not assume otherwise.
- **Maximum file size ~4 GiB** (see inode layout). Maximum name length 48
  bytes. Maximum path depth is limited only by the caller's buffer.

## Constants

| Item | Value |
|---|---|
| Magic | `FISIXFS1` (8 ASCII bytes, offset 0) |
| Version | 1 (`u32`, little-endian) |
| Block size | 4096 bytes (stored in the superblock; v1 drivers must accept only 4096) |
| Sector assumption | 512-byte sectors; a volume must be a whole number of blocks |
| Minimum volume | 16 blocks (64 KiB); `mkfs.ffs` refuses anything smaller |
| Inode size | 128 bytes |
| Directory entry size | 64 bytes |
| GPT partition type GUID | `f668494f-2b86-4a59-9581-313cad90bcf4` |
| Reserved inode 0 | never used (0 means "no inode" in directory entries) |
| Root inode | 1 |

All multi-byte integers are **little-endian**. All structures are packed;
do not rely on compiler padding — read/write fields at the byte offsets given.

## Volume layout (in 4096-byte blocks)

```
Block 0              Superblock (only the first 512 bytes are defined;
                     the rest of the block must be zero)
Blocks 1 .. 1+B-1    Block allocation bitmap (B blocks)
Blocks ...           Inode table (I blocks, inode_count * 128 bytes)
Blocks ...           Data blocks (everything else)
```

`mkfs.ffs` computes, in order:

```
bitmap_blocks      = ceil(total_blocks / (4096 * 8))
inode_count        = max(64, total_blocks / 16)
inode_table_blocks = ceil(inode_count * 128 / 4096)
bitmap_start       = 1
inode_table_start  = 1 + bitmap_blocks
data_start         = inode_table_start + inode_table_blocks
```

Block 0, the bitmap blocks and the inode-table blocks are marked used in the
bitmap at format time. The root directory occupies data block `data_start`,
contains the entries `.` (inode 1) and `..` (inode 1), and is marked used.

## Superblock (block 0, first 512 bytes)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 8 | `magic` | `FISIXFS1` |
| 8 | 4 | `version` | 1 |
| 12 | 4 | `block_size` | 4096 |
| 16 | 8 | `total_blocks` | blocks in the volume |
| 24 | 8 | `inode_count` | inodes in the table |
| 32 | 8 | `inode_table_start` | first inode-table block |
| 40 | 8 | `inode_table_blocks` | inode-table size in blocks |
| 48 | 8 | `bitmap_start` | first bitmap block (= 1) |
| 56 | 8 | `bitmap_blocks` | bitmap size in blocks |
| 64 | 8 | `data_start` | first data block |
| 72 | 8 | `root_inode` | 1 |
| 80 | 8 | `free_blocks` | blocks free at last clean update |
| 88 | 32 | `label` | volume label, UTF-8, NUL-padded, not necessarily NUL-terminated if full |
| 120 | 16 | `uuid` | random 128-bit volume id |
| 136 | 4 | `flags` | bit 0 = clean (1 = cleanly unmounted / freshly formatted) |
| 140 | 4 | `generation` | increments on every mount that writes |
| 144 | 4 | `crc32` | CRC32 (IEEE, poly 0xEDB88320, init 0xFFFFFFFF, final XOR) of bytes 0..511 of this block with this field treated as zero |
| 148 | 364 | `reserved` | zero |

A driver must refuse to mount if: magic is wrong, version != 1,
`block_size` != 4096, `total_blocks` is 0 or exceeds the device size,
`inode_table_start + inode_table_blocks > data_start`, `data_start >=
total_blocks`, or the CRC32 does not match. If `flags & 1` is clear, the
volume was not cleanly unmounted: mount read/write anyway (v1 has no replay),
but warn, and set the flag on clean unmount.

## Inode (128 bytes)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 1 | `type` | 0 = free, 1 = regular file, 2 = directory |
| 1 | 1 | `flags` | reserved, zero |
| 2 | 2 | `reserved` | zero |
| 4 | 4 | `size` | file size in bytes (`u32`; files are < 4 GiB in v1) |
| 8 | 8 | `mtime` | seconds since Unix epoch |
| 16 | 8 | `atime` | seconds since Unix epoch |
| 24 | 8 | `ctime` | seconds since Unix epoch |
| 32 | 4 | `link_count` | 1 in v1 |
| 36 | 4 | `mode` | Unix-style mode bits (e.g. 0100644 file, 0040755 dir) |
| 40 | 8 | `direct[0]` | data block number, 0 = unmapped |
| 48 | 8 | `direct[1]` | |
| 56 | 8 | `direct[2]` | |
| 64 | 8 | `direct[3]` | |
| 72 | 8 | `direct[4]` | |
| 80 | 8 | `direct[5]` | |
| 88 | 8 | `direct[6]` | |
| 96 | 8 | `direct[7]` | |
| 104 | 8 | `indirect` | block holding 512 `u64` data-block numbers, 0 = none |
| 112 | 8 | `double_indirect` | block holding 512 `u64` indirect-block numbers, 0 = none |
| 120 | 8 | `reserved2` | zero |

Block numbers are absolute volume block numbers. Block number 0 is never a
valid data block (it is the superblock), so 0 doubles as "unmapped".

Logical block `n` of a file maps as:

- `n < 8` → `direct[n]`
- `8 <= n < 520` → `indirect[(n - 8)]` (indirect block holds 512 entries:
  4096 / 8)
- `520 <= n < 524808` → `double_indirect[(n - 520) / 512]` gives an indirect
  block, whose `[(n - 520) % 512]` entry is the data block.

Maximum file size: `(8 + 512 + 512*512) * 4096 = 1,075,871,744` bytes
(~1 GiB; the `size` field allows up to 4 GiB, but the
mapping caps a file at 262,664 blocks). Reading an unmapped logical block
returns zeroes. Writing to an unmapped logical block allocates it.

## Directory entry (64 bytes)

A directory is a regular sequence of 64-byte entries in its data blocks.
An entry with `inode == 0` is free and must be skipped; entries are scanned
in order and scanning stops at the end of the directory's allocated blocks
(there is no end marker — a directory's size is `entry_count * 64`).

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 8 | `inode` | inode number, 0 = free slot |
| 8 | 1 | `type` | 1 = file, 2 = directory (mirrors the inode) |
| 9 | 1 | `name_len` | length of the name in bytes, 1..48 |
| 10 | 6 | `reserved` | zero |
| 16 | 48 | `name` | UTF-8 name bytes, no NUL terminator, zero-padded |

Names may not contain `/` or NUL, may not be `.` or `..` (those are created
by `mkdir` for every directory, including the root, where both point at
inode 1), and are case-sensitive. Every directory's first two entries are
`.` and `..` in that order.

## Block bitmap

One bit per volume block, little-endian bit order within each byte
(bit `i` of block `b` is byte `b / 8`, bit `b % 8`; bit value 1 = used,
0 = free). The bitmap covers all blocks, including the superblock, the
bitmap itself and the inode table. Allocation always takes the lowest free
block number at or above `data_start` (first-fit); freeing a block clears
its bit. `free_blocks` in the superblock is a hint, updated on clean
unmount/format — drivers must recount from the bitmap if they need an exact
number, and must never trust `free_blocks` over the bitmap.

## Write order (crash consistency, no journal)

When modifying a file, a driver must write in this order:

1. Allocate and write the new data blocks.
2. Write the updated inode (size, block pointers).
3. Update the bitmap on disk.
4. If the operation creates/deletes/renames a name, write the directory
   block last.
5. Update the superblock (`free_blocks`, clear the clean flag on mount,
   set it on unmount) last.

A crash before step 4 can leak blocks (allocated but unreferenced) — that is
recoverable by a bitmap rebuild — but can never produce a directory entry
pointing at garbage, because the inode and its data are on disk before the
name that reaches them.

## Reference implementation

The reference implementation is `kernel/drivers/ffs_core.c` (freestanding
C, no libc beyond `stdint.h`/`stddef.h`/`string.h`), shared by:

- FisixOS kernel driver: `kernel/drivers/ffs.c` / `ffs.h`
- Host formatter: `tools/mkfs.ffs.c` (also `tools/ffs_tool.py` for
  inspection without mounting)
- Linux FUSE driver: `ffs/linux/ffs_fuse.c` (same core, host libc)
- BSD FUSE driver: `ffs/bsd/ffs_fuse_bsd.c` (same core, FreeBSD libfuse)
- Windows WinFsp driver: `ffs/windows/ffs_winfsp.c`
- GRUB module: `ffs/grub/ffs.c` (read-only, follows the GRUB fs-module
  pattern)
- rEFInd driver: `ffs/refind/ffs.c` (read-only, follows the rEFInd
  filesystem-driver pattern)

If any driver disagrees with this document, this document wins — fix the
driver, not the spec, and bump the spec's version note.

## Future work (v2, not in this stage)

- Journaling (small circular journal after the inode table; replay on mount).
- `ffsck` (bitmap rebuild + directory check).
- Symlinks, hard links, extended attributes.
- Larger files via extents (replacing double-indirect mapping).
- Case-insensitive lookup option for Windows interop.

## Test vectors

A 1 MiB volume formatted by `mkfs.ffs` (label `FFSTEST`) has
`total_blocks = 256`, `bitmap_blocks = 1`, `inode_count = 64`,
`inode_table_blocks = 2`, `data_start = 4`, root directory at block 4 with
entries `.` and `..`. These numbers are a consequence of the formulas
above, not magic constants — any implementation that follows the formulas
must produce them. The host test suite in `ffs/tests/` verifies exactly
this, plus a write/read round-trip, nested directories, truncate, delete,
and persistence across a remount (re-read from the image file).
