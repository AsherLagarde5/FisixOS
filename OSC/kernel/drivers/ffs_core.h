/* FFS - Fisix File System, reference core (GPLv2).
 * Freestanding C: only <stdint.h>, <stddef.h>, <string.h>.
 * Operates on a whole volume image in memory (uint8_t *img, size_t len),
 * so the same code serves the FisixOS kernel driver, the host mkfs tool
 * and the FUSE drivers. On-disk format: see docs/FFS.md (the spec wins
 * over this code if they ever disagree).
 * NOT reentrant: one static 4096-byte scratch block is shared. Callers
 * that need concurrency must serialise (the FUSE drivers do).
 * Returns 0 on success, negative on error; -2 means "not found".
 */
#ifndef FISIX_FFS_CORE_H
#define FISIX_FFS_CORE_H

#include <stdint.h>
#include <stddef.h>

#define FFS_BLOCK_SIZE 4096u
#define FFS_MAGIC "FISIXFS1"
#define FFS_VERSION 1u
#define FFS_INODE_SIZE 128u
#define FFS_DIRENT_SIZE 64u
#define FFS_MAX_NAME 48u
#define FFS_DIRECT_COUNT 8u
#define FFS_PTRS_PER_BLOCK (FFS_BLOCK_SIZE / 8u) /* 512 */
#define FFS_MAX_BLOCKS_PER_FILE (FFS_DIRECT_COUNT + FFS_PTRS_PER_BLOCK + \
                                 FFS_PTRS_PER_BLOCK * FFS_PTRS_PER_BLOCK)
#define FFS_TYPE_FREE 0u
#define FFS_TYPE_FILE 1u
#define FFS_TYPE_DIR 2u
#define FFS_MIN_BLOCKS 16u

/* Seconds since epoch stamped into new/updated inodes. Host tools and the
 * FUSE drivers set this; the kernel leaves it at 0 (no clock yet). */
extern uint64_t ffs_now_seconds;

typedef struct {    uint8_t *img;
    size_t len;
    uint64_t total_blocks;
    uint64_t inode_count;
    uint64_t inode_table_start;
    uint64_t inode_table_blocks;
    uint64_t bitmap_start;
    uint64_t bitmap_blocks;
    uint64_t data_start;
    uint64_t free_blocks;
    char label[33];
} ffs_vol_t;

int ffs_format(uint8_t *img, size_t len, const char *label);
int ffs_mount(ffs_vol_t *vol, uint8_t *img, size_t len);
/* Recompute free_blocks from the bitmap and write the superblock back. */
int ffs_sync(ffs_vol_t *vol);
uint32_t ffs_crc32(const uint8_t *data, size_t len);

int ffs_mkdir(ffs_vol_t *vol, const char *path);
int ffs_write_file(ffs_vol_t *vol, const char *path,
                   const uint8_t *data, uint32_t len);
int ffs_read_file(ffs_vol_t *vol, const char *path,
                  uint8_t *out, size_t out_cap, uint32_t *out_len);
int ffs_list(ffs_vol_t *vol, const char *path,
             char *out, size_t out_cap);
int ffs_delete(ffs_vol_t *vol, const char *path);
int ffs_truncate(ffs_vol_t *vol, const char *path, uint32_t size);
int ffs_rename(ffs_vol_t *vol, const char *old_path, const char *new_path);
/* Rename a regular file. Directories cannot be renamed in v1 (the ".."
 * entries inside a moved directory would go stale). Returns 0 or <0. */
int ffs_stat(ffs_vol_t *vol, const char *path,
             uint8_t *type_out, uint32_t *size_out);
/* Low-level helpers, used by the bootloader drivers too. */
int ffs_read_inode(ffs_vol_t *vol, uint64_t ino, uint8_t *inode_out);
int ffs_lookup(ffs_vol_t *vol, const char *path, uint64_t *ino_out);

#endif
