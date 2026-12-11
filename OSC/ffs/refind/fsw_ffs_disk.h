/**
 * \file fsw_ffs_disk.h
 * FFS (Fisix File System) on-disk structures for the rEFInd driver.
 * On-disk format: see FisixOS docs/FFS.md. All integers little-endian.
 * This driver is read-only, like every other rEFInd filesystem driver.
 */

#ifndef _FSW_FFS_DISK_H_
#define _FSW_FFS_DISK_H_

#include "fsw_core.h"

#define FFS_BLOCK_SIZE          4096
#define FFS_INODE_SIZE          128
#define FFS_DIRENT_SIZE         64
#define FFS_MAX_NAME            48
#define FFS_DIRECT_COUNT        8
#define FFS_PTRS_PER_BLOCK      (FFS_BLOCK_SIZE / 8)
#define FFS_TYPE_FILE           1
#define FFS_TYPE_DIR            2
#define FFS_ROOT_INO            1

/* Superblock: block 0, first 512 bytes defined. Packed, LE. */
struct ffs_super_block {
    fsw_u8      magic[8];           /* "FISIXFS1" */
    fsw_u32     version;            /* 1 */
    fsw_u32     block_size;         /* 4096 */
    fsw_u64     total_blocks;
    fsw_u64     inode_count;
    fsw_u64     inode_table_start;
    fsw_u64     inode_table_blocks;
    fsw_u64     bitmap_start;
    fsw_u64     bitmap_blocks;
    fsw_u64     data_start;
    fsw_u64     root_inode;         /* 1 */
    fsw_u64     free_blocks;
    fsw_u8      label[32];
    fsw_u8      uuid[16];
    fsw_u32     flags;
    fsw_u32     generation;
    fsw_u32     crc32;
    fsw_u8      reserved[364];
};

/* Inode: 128 bytes. */
struct ffs_inode {
    fsw_u8      type;               /* 0 free, 1 file, 2 dir */
    fsw_u8      flags;
    fsw_u16     reserved;
    fsw_u32     size;
    fsw_u64     mtime;
    fsw_u64     atime;
    fsw_u64     ctime;
    fsw_u32     link_count;
    fsw_u32     mode;
    fsw_u64     direct[FFS_DIRECT_COUNT];
    fsw_u64     indirect;
    fsw_u64     double_indirect;
    fsw_u64     reserved2;
};

/* Directory entry: 64 bytes. */
struct ffs_dir_entry {
    fsw_u64     inode;
    fsw_u8      type;
    fsw_u8      name_len;
    fsw_u8      reserved[6];
    fsw_u8      name[FFS_MAX_NAME];
};

#endif
