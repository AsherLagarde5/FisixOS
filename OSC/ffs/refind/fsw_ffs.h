/**
 * \file fsw_ffs.h
 * FFS (Fisix File System) driver header for rEFInd.
 */

#ifndef _FSW_FFS_H_
#define _FSW_FFS_H_

#define VOLSTRUCTNAME fsw_ffs_volume
#define DNODESTRUCTNAME fsw_ffs_dnode
#include "fsw_core.h"

#include "fsw_ffs_disk.h"

/**
 * FFS: Volume structure with FFS-specific data.
 */
struct fsw_ffs_volume {
    struct fsw_volume g;            //!< Generic volume structure

    struct ffs_super_block *sb;     //!< Full raw FFS superblock structure
};

/**
 * FFS: Dnode structure with FFS-specific data.
 */
struct fsw_ffs_dnode {
    struct fsw_dnode g;             //!< Generic dnode structure

    struct ffs_inode *raw;          //!< Full raw inode structure
};

#endif
