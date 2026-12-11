/**
 * \file fsw_ffs.c
 * FFS (Fisix File System) driver code for rEFInd.
 *
 * Read-only driver following the pattern of fsw_ext2.c in this directory:
 * it implements the FSW dispatch table (volume_mount/free/stat,
 * dnode_fill/free/stat, get_extent, dir_lookup/dir_read) over the FFS
 * on-disk format documented in FisixOS docs/FFS.md. FFS has no symlinks
 * in v1, so readlink always reports "not found".
 *
 * Original implementation, GPLv2 (like FisixOS and the FSW core it
 * builds against). Written from docs/FFS.md, not derived from any
 * other filesystem's driver.
 */

#include "fsw_ffs.h"


// functions

static fsw_status_t fsw_ffs_volume_mount(struct fsw_ffs_volume *vol);
static void         fsw_ffs_volume_free(struct fsw_ffs_volume *vol);
static fsw_status_t fsw_ffs_volume_stat(struct fsw_ffs_volume *vol, struct fsw_volume_stat *sb);

static fsw_status_t fsw_ffs_dnode_fill(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno);
static void         fsw_ffs_dnode_free(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno);
static fsw_status_t fsw_ffs_dnode_stat(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno,
                                       struct fsw_dnode_stat *sb);
static fsw_status_t fsw_ffs_get_extent(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno,
                                       struct fsw_extent *extent);

static fsw_status_t fsw_ffs_dir_lookup(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno,
                                       struct fsw_string *lookup_name, struct fsw_ffs_dnode **child_dno);
static fsw_status_t fsw_ffs_dir_read(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno,
                                     struct fsw_shandle *shand, struct fsw_ffs_dnode **child_dno);
static fsw_status_t fsw_ffs_read_dentry(struct fsw_shandle *shand, struct ffs_dir_entry *entry);

static fsw_status_t fsw_ffs_readlink(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno,
                                     struct fsw_string *link);

//
// Dispatch Table
//

struct fsw_fstype_table   FSW_FSTYPE_TABLE_NAME(ffs) = {
    { FSW_STRING_TYPE_ISO88591, 3, 3, "ffs" },
    sizeof(struct fsw_ffs_volume),
    sizeof(struct fsw_ffs_dnode),

    fsw_ffs_volume_mount,
    fsw_ffs_volume_free,
    fsw_ffs_volume_stat,
    fsw_ffs_dnode_fill,
    fsw_ffs_dnode_free,
    fsw_ffs_dnode_stat,
    fsw_ffs_get_extent,
    fsw_ffs_dir_lookup,
    fsw_ffs_dir_read,
    fsw_ffs_readlink,
};

/**
 * Mount an FFS volume. Reads the superblock and constructs the
 * root directory dnode.
 */

static fsw_status_t fsw_ffs_volume_mount(struct fsw_ffs_volume *vol)
{
    fsw_status_t    status;
    void            *buffer;
    struct fsw_string s;
    int             i;

    // allocate memory to keep the superblock around
    status = fsw_alloc(sizeof(struct ffs_super_block), &vol->sb);
    if (status)
        return status;

    // read the superblock (block 0; block size is fixed at 4096 in FFS v1)
    fsw_set_blocksize(vol, FFS_BLOCK_SIZE, FFS_BLOCK_SIZE);
    status = fsw_block_get(vol, 0, 0, &buffer);
    if (status)
        return status;
    fsw_memcpy(vol->sb, buffer, sizeof(struct ffs_super_block));
    fsw_block_release(vol, 0, buffer);

    // check the superblock (magic, version, geometry)
    {
        static const char magic[8] = { 'F', 'I', 'S', 'I', 'X', 'F', 'S', '1' };
        int i;
        for (i = 0; i < 8; i++)
            if (vol->sb->magic[i] != (fsw_u8)magic[i])
                return FSW_UNSUPPORTED;
    }
    if (vol->sb->version != 1)
        return FSW_UNSUPPORTED;
    if (vol->sb->block_size != FFS_BLOCK_SIZE)
        return FSW_UNSUPPORTED;
    if (vol->sb->total_blocks == 0 ||
        vol->sb->data_start >= vol->sb->total_blocks ||
        vol->sb->inode_table_start + vol->sb->inode_table_blocks > vol->sb->data_start ||
        vol->sb->root_inode != FFS_ROOT_INO)
        return FSW_UNSUPPORTED;

    // volume label
    for (i = 0; i < 32; i++)
        if (vol->sb->label[i] == 0)
            break;
    s.type = FSW_STRING_TYPE_ISO88591;
    s.size = s.len = i;
    s.data = vol->sb->label;
    status = fsw_strdup_coerce(&vol->g.label, vol->g.host_string_type, &s);
    if (status)
        return status;

    // setup the root dnode
    status = fsw_dnode_create_root(vol, FFS_ROOT_INO, &vol->g.root);
    if (status)
        return status;

    return FSW_SUCCESS;
}

/**
 * Free the volume data structure.
 */

static void fsw_ffs_volume_free(struct fsw_ffs_volume *vol)
{
    if (vol->sb)
        fsw_free(vol->sb);
}

static fsw_status_t fsw_ffs_volume_stat(struct fsw_ffs_volume *vol, struct fsw_volume_stat *sb)
{
    sb->total_bytes = (fsw_u64)vol->sb->total_blocks * vol->g.log_blocksize;
    sb->free_bytes  = (fsw_u64)vol->sb->free_blocks  * vol->g.log_blocksize;
    return FSW_SUCCESS;
}

/**
 * Fill in a dnode from its inode on disk.
 */

static fsw_status_t fsw_ffs_dnode_fill(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno)
{
    fsw_status_t    status;
    fsw_u64         ino_bno, ino_index;
    fsw_u8          *buffer;

    if (dno->raw)
        return FSW_SUCCESS;

    // read the block holding this inode (128-byte inodes, 32 per 4K block)
    ino_bno = vol->sb->inode_table_start +
        (dno->g.dnode_id * FFS_INODE_SIZE) / FFS_BLOCK_SIZE;
    ino_index = (dno->g.dnode_id * FFS_INODE_SIZE) % FFS_BLOCK_SIZE / FFS_INODE_SIZE;
    status = fsw_block_get(vol, ino_bno, 2, (void **)&buffer);
    if (status)
        return status;

    // keep our inode around
    status = fsw_memdup((void **)&dno->raw, buffer + ino_index * FFS_INODE_SIZE, FFS_INODE_SIZE);
    fsw_block_release(vol, ino_bno, buffer);
    if (status)
        return status;

    // get info from the inode
    dno->g.size = dno->raw->size;
    if (dno->raw->type == FFS_TYPE_FILE)
        dno->g.type = FSW_DNODE_TYPE_FILE;
    else if (dno->raw->type == FFS_TYPE_DIR)
        dno->g.type = FSW_DNODE_TYPE_DIR;
    else
        dno->g.type = FSW_DNODE_TYPE_SPECIAL;

    return FSW_SUCCESS;
}

static void fsw_ffs_dnode_free(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno)
{
    (void)vol;
    if (dno->raw)
        fsw_free(dno->raw);
    dno->raw = NULL;
}

static fsw_status_t fsw_ffs_dnode_stat(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno,
                                       struct fsw_dnode_stat *sb)
{
    (void)vol;
    sb->used_bytes = ((dno->g.size + FFS_BLOCK_SIZE - 1) / FFS_BLOCK_SIZE) * FFS_BLOCK_SIZE;
    fsw_store_time_posix(sb, FSW_DNODE_STAT_CTIME, (fsw_u32)dno->raw->ctime);
    fsw_store_time_posix(sb, FSW_DNODE_STAT_ATIME, (fsw_u32)dno->raw->atime);
    fsw_store_time_posix(sb, FSW_DNODE_STAT_MTIME, (fsw_u32)dno->raw->mtime);
    fsw_store_attr_posix(sb, (fsw_u16)dno->raw->mode);
    return FSW_SUCCESS;
}

/**
 * Map one logical block of a file to a physical block (or a hole).
 * The caller has checked that the requested logical block is within
 * the file's size.
 */

static fsw_status_t fsw_ffs_get_extent(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno,
                                       struct fsw_extent *extent)
{
    fsw_status_t    status;
    fsw_u64         bno, phys = 0;
    fsw_u64         *buffer;

    extent->type = FSW_EXTENT_TYPE_PHYSBLOCK;
    extent->log_count = 1;
    bno = extent->log_start;

    if (bno < FFS_DIRECT_COUNT) {
        phys = dno->raw->direct[bno];
    } else if (bno < FFS_DIRECT_COUNT + FFS_PTRS_PER_BLOCK) {
        if (dno->raw->indirect) {
            status = fsw_block_get(vol, dno->raw->indirect, 1, (void **)&buffer);
            if (status)
                return status;
            phys = buffer[bno - FFS_DIRECT_COUNT];
            fsw_block_release(vol, dno->raw->indirect, buffer);
        }
    } else {
        fsw_u64 rem = bno - FFS_DIRECT_COUNT - FFS_PTRS_PER_BLOCK;
        fsw_u64 outer = rem / FFS_PTRS_PER_BLOCK;
        fsw_u64 inner = rem % FFS_PTRS_PER_BLOCK;
        fsw_u64 ind = 0;
        if (dno->raw->double_indirect) {
            status = fsw_block_get(vol, dno->raw->double_indirect, 1, (void **)&buffer);
            if (status)
                return status;
            ind = buffer[outer];
            fsw_block_release(vol, dno->raw->double_indirect, buffer);
            if (ind) {
                status = fsw_block_get(vol, ind, 1, (void **)&buffer);
                if (status)
                    return status;
                phys = buffer[inner];
                fsw_block_release(vol, ind, buffer);
            }
        }
    }

    if (phys == 0) {
        extent->type = FSW_EXTENT_TYPE_SPARSE;
    } else {
        extent->phys_start = phys;
    }
    return FSW_SUCCESS;
}

/**
 * Read one 64-byte directory entry from a directory handle, skipping
 * free slots. Returns an entry with inode == 0 at end of directory.
 */

static fsw_status_t fsw_ffs_read_dentry(struct fsw_shandle *shand, struct ffs_dir_entry *entry)
{
    fsw_status_t    status;
    fsw_u32         buffer_size;

    while (1) {
        buffer_size = FFS_DIRENT_SIZE;
        status = fsw_shandle_read(shand, &buffer_size, entry);
        if (status)
            return status;
        if (buffer_size < FFS_DIRENT_SIZE) {
            entry->inode = 0;
            return FSW_SUCCESS;
        }
        if (entry->inode != 0)
            return FSW_SUCCESS;
        /* free slot: keep scanning */
    }
}

static fsw_status_t fsw_ffs_dir_lookup(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno,
                                       struct fsw_string *lookup_name, struct fsw_ffs_dnode **child_dno_out)
{
    fsw_status_t    status;
    struct fsw_shandle shand;
    fsw_u64         child_ino;
    struct ffs_dir_entry entry;
    struct fsw_string entry_name;

    (void)vol;
    entry_name.type = FSW_STRING_TYPE_ISO88591;

    status = fsw_shandle_open(dno, &shand);
    if (status)
        return status;

    child_ino = 0;
    while (child_ino == 0) {
        status = fsw_ffs_read_dentry(&shand, &entry);
        if (status)
            goto errorexit;
        if (entry.inode == 0) {
            status = FSW_NOT_FOUND;
            goto errorexit;
        }
        entry_name.len = entry_name.size = entry.name_len;
        entry_name.data = entry.name;
        if (fsw_streq(lookup_name, &entry_name)) {
            child_ino = entry.inode;
            break;
        }
    }

    status = fsw_dnode_create(dno, child_ino, FSW_DNODE_TYPE_UNKNOWN, &entry_name, child_dno_out);

errorexit:
    fsw_shandle_close(&shand);
    return status;
}

static fsw_status_t fsw_ffs_dir_read(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno,
                                     struct fsw_shandle *shand, struct fsw_ffs_dnode **child_dno_out)
{
    fsw_status_t    status;
    struct ffs_dir_entry entry;
    struct fsw_string entry_name;

    (void)vol;
    (void)dno;
    while (1) {
        status = fsw_ffs_read_dentry(shand, &entry);
        if (status)
            return status;
        if (entry.inode == 0)
            return FSW_NOT_FOUND;
        if ((entry.name_len == 1 && entry.name[0] == '.') ||
            (entry.name_len == 2 && entry.name[0] == '.' && entry.name[1] == '.'))
            continue;
        break;
    }

    entry_name.type = FSW_STRING_TYPE_ISO88591;
    entry_name.len = entry_name.size = entry.name_len;
    entry_name.data = entry.name;

    status = fsw_dnode_create(dno, entry.inode, FSW_DNODE_TYPE_UNKNOWN, &entry_name, child_dno_out);
    return status;
}

static fsw_status_t fsw_ffs_readlink(struct fsw_ffs_volume *vol, struct fsw_ffs_dnode *dno,
                                     struct fsw_string *link_target)
{
    /* FFS v1 has no symlinks. */
    (void)vol;
    (void)dno;
    (void)link_target;
    return FSW_NOT_FOUND;
}

// EOF
